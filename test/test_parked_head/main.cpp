#include <unity.h>

#include <cctype>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../support/fake_config.h"
#include "../support/fake_platform.h"
#include "../support/fake_provider_deps.h"
#include "nimbus/harness/engine.h"
#include "nimbus/harness/providers.h"
#include "nimbus/harness/test_answer_transport.h"
#include "nimbus/orch/billing_refusal.h"
#include "nimbus/orch/head_loop.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/provider_slots.h"

// Storm leg c on the host: a provider out of credit is parked, and the owner's next
// messages make no request to it.
//
// On 22 Oct the storm suite drove a unit whose only keyed provider refused for credit
// (Anthropic's 400 "credit balance is too low", a 429 insufficient_quota, a 402). The
// first message made one request and parked the provider for every seam, but the next
// message asked the parked provider again (the head was "asked anyway" with every host
// parked) and the owner was told twice. The acceptance (PRD addendum, 21 Oct): zero
// requests to a parked provider; the owner is told once.
//
// The rig is the turn engine over the REAL fabric loop (providers::runFabricLoop on a
// fake HTTP transport) and the real park, bound like the device, plus the single-shot
// path (a tool loop without the fabric) over scripted adapters. Every recorded refusal
// shape, on every provider as the only keyed one, on both paths:
//   - the first message: one request, the provider parks, one notice;
//   - the next message: no request, one short answer that names no cause again;
//   - every later message of the episode: no request, nothing sent;
//   - the timed re-check is the only request after that; a key change is a new start;
//     an answer ends the episode.
// The same for a refused key (401, or a 403 for a model or endpoint): no request until
// the key changes or the re-check, the notice once, one short answer ("... rejected its
// key: update it under Assistant > Models."), then silence. Counter-tests: a paused
// host is never asked, another open provider still answers, a new key is asked at once.

namespace {

namespace orch = nimbus::orch;
namespace providers = agent::providers;
using agent::TurnEngine;
using harness_test::FakeConfig;
using harness_test::FakePlatform;
using harness_test::FakeProviderDeps;
using harness_test::LogCapture;

const char* const kHosts[] = {"anthropic", "openai", "mistral"};

// The words the storm suite reads as an owner notice (tests/hil/storm leg c): the
// short answer carries none of them, or the episode reached the owner twice.
const char* const kNoticeWords[] = {"credit", "billing", "quota", "payment", "paused", "plan"};

// The short answer names the cause again since the owner's copy pass of 15 Dec 2026 (billingShortAnswer): it is the
// episode's one answer, never a second notice, so it is told apart by its whole shape.
bool isShortCreditAnswer(const std::string& text) {
  return text.rfind("Not answered: ", 0) == 0 &&
         text.find(" is still refusing requests for this account. Replies start again by themselves once it accepts "
                   "them.") != std::string::npos;
}

bool hasNoticeWords(const std::string& text) {
  if (isShortCreditAnswer(text)) return false;
  std::string low;
  for (char c : text) low += (char)std::tolower((unsigned char)c);
  for (const char* w : kNoticeWords)
    if (low.find(w) != std::string::npos) return true;
  return false;
}

// One recorded refusal: the provider's answer (the fabric path) and the error line its
// single-shot adapter reports for it (the single-shot path).
struct Shape {
  const char* name;
  const char* host;
  const char* apiHost;
  int status;
  const char* body;
  const char* errLine;
  bool key = false;   // a refused key (Auth), else out of credit (Billing)
};

const Shape kShapes[] = {
    {"anthropic credit 400", "anthropic", "api.anthropic.com", 400,
     "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"Your credit balance is too "
     "low to access the Anthropic API. Please go to Plans & Billing to upgrade or purchase credits.\"}}",
     "messages HTTP 400: Your credit balance is too low to access the Anthropic API."},
    {"anthropic quota 429", "anthropic", "api.anthropic.com", 429,
     "{\"error\":{\"message\":\"You exceeded your current quota, please check your plan and billing details.\","
     "\"type\":\"insufficient_quota\",\"code\":\"insufficient_quota\"}}",
     "messages HTTP 429: You exceeded your current quota, please check your plan and billing details."},
    {"anthropic 402", "anthropic", "api.anthropic.com", 402,
     "{\"error\":{\"message\":\"Payment required: add credit to continue.\",\"code\":402}}",
     "messages HTTP 402: Payment required: add credit to continue."},
    {"openai quota 429", "openai", "api.openai.com", 429,
     "{\"error\":{\"message\":\"You exceeded your current quota, please check your plan and billing details.\","
     "\"type\":\"insufficient_quota\",\"code\":\"insufficient_quota\"}}",
     "resp HTTP 429: You exceeded your current quota, please check your plan and billing details."},
    {"openai no credits 429", "openai", "api.openai.com", 429,
     "{\"error\":{\"message\":\"You have no credits remaining. Add credits to continue using the API.\"}}",
     "resp HTTP 429: You have no credits remaining. Add credits to continue using the API."},
    {"openai 402", "openai", "api.openai.com", 402, "{\"error\":{\"message\":\"Payment Required\"}}",
     "resp HTTP 402: Payment Required"},
    {"mistral 402", "mistral", "api.mistral.ai", 402, "{\"detail\":\"Payment Required\"}",
     "chat HTTP 402: Payment Required"},
    {"mistral quota 429", "mistral", "api.mistral.ai", 429,
     "{\"message\":\"You exceeded your current quota\",\"code\":\"insufficient_quota\"}",
     "chat HTTP 429: You exceeded your current quota (insufficient_quota)"},
    // Refused keys: a 401 closes every seam, a 403 (one model or endpoint) the chat seam.
    {"anthropic key 401", "anthropic", "api.anthropic.com", 401,
     "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}",
     "messages HTTP 401: invalid x-api-key", true},
    {"anthropic key 403", "anthropic", "api.anthropic.com", 403,
     "{\"type\":\"error\",\"error\":{\"type\":\"permission_error\",\"message\":\"Your API key does not "
     "have permission to use the specified resource.\"}}",
     "messages HTTP 403: Your API key does not have permission to use the specified resource.", true},
    {"openai key 401", "openai", "api.openai.com", 401,
     "{\"error\":{\"message\":\"Incorrect API key provided.\",\"type\":\"invalid_request_error\","
     "\"code\":\"invalid_api_key\"}}",
     "resp HTTP 401: Incorrect API key provided.", true},
    {"openai key 403", "openai", "api.openai.com", 403,
     "{\"error\":{\"message\":\"You are not allowed to sample from this model\",\"type\":\"invalid_request_error\"}}",
     "resp HTTP 403: You are not allowed to sample from this model", true},
    {"mistral key 401", "mistral", "api.mistral.ai", 401, "{\"message\":\"Unauthorized\"}",
     "chat HTTP 401: Unauthorized", true},
    {"mistral key 403", "mistral", "api.mistral.ai", 403, "{\"message\":\"Forbidden\"}", "chat HTTP 403: Forbidden",
     true},
};

const char* apiHostOf(const std::string& host) {
  if (host == "anthropic") return "api.anthropic.com";
  if (host == "openai") return "api.openai.com";
  return "api.mistral.ai";
}

// A served final round in each provider's wire shape (the orch_turn tool call).
std::string finalBody(const std::string& host) {
  if (host == "anthropic")
    return "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_f\",\"name\":\"orch_turn\","
           "\"input\":{\"reply\":\"done\"}}],\"stop_reason\":\"tool_use\"}";
  if (host == "openai")
    return "{\"id\":\"r\",\"status\":\"completed\",\"output\":[{\"type\":\"function_call\","
           "\"call_id\":\"c\",\"name\":\"orch_turn\",\"arguments\":\"{\\\"reply\\\":\\\"done\\\"}\"}]}";
  return "{\"choices\":[{\"finish_reason\":\"tool_calls\",\"message\":{\"content\":\"\","
         "\"tool_calls\":[{\"id\":\"abcdefghi\",\"function\":{\"name\":\"orch_turn\","
         "\"arguments\":\"{\\\"reply\\\":\\\"done\\\"}\"}}]}}]}";
}

// The three head paths: the plain single shot (tool loop off), the tool loop without
// the fabric (mid-turn failover off, or a head the fabric cannot drive), the fabric.
enum class Path { SingleShot, LoopNoFabric, Fabric };
const Path kPaths[] = {Path::SingleShot, Path::LoopNoFabric, Path::Fabric};
const char* pathName(Path p) {
  return p == Path::Fabric ? "fabric" : p == Path::LoopNoFabric ? "tool loop without the fabric" : "single shot";
}

// The engine bound like the device: the real fabric loop and park over one fake
// transport whose clock and keys are the rig's, and scripted single-shot adapters.
struct ParkRig {
  FakePlatform plat;
  FakeConfig cfg;
  FakeProviderDeps wire;
  providers::ProviderDeps pd;
  std::vector<std::string> delivered;
  std::vector<std::string> rows;   // the chat's assistant history rows (apply.captureAssistant)
  agent::TestAnswerTransport scripted{&wire.http};   // the bench's PROVFAULT seat (lane CLAMP)
  std::map<std::string, int> singleShotAttempts;
  std::map<std::string, std::string> singleShotErr;   // per host: "" = served
  std::unique_ptr<TurnEngine> eng;
  bool fabric;

  ParkRig(const std::vector<std::string>& keyed, Path path) : fabric(path == Path::Fabric) {
    providers::clearHostParks();
    for (const char* h : kHosts) orch::billingEpisodeEnd(h);
    cfg.keyed = std::set<std::string>(keyed.begin(), keyed.end());
    cfg.midFail = fabric;
    cfg.toolLoop = path != Path::SingleShot;
    pd = wire.contract();
    pd.nowMs = [this] { return plat.ms; };
    pd.key = [this](const char* h) {
      auto it = cfg.keys.find(h);
      return it == cfg.keys.end() ? std::string() : it->second;
    };
    TurnEngine::Deps d;
    d.cfg = cfg.contract();
    d.platform = plat.contract();
    d.deliver = [this](const std::string&, const std::string& t) { delivered.push_back(t); };
    d.apply.deliver = d.deliver;
    d.apply.captureAssistant = [this](const std::string&, const std::string& t) { rows.push_back(t); };
    d.toolSpecs = [](const orch::Principal&) {
      return std::vector<orch::ToolRegistry::Spec>{
          {"memory_search", "search the memory", "{\"type\":\"object\",\"properties\":{}}"}};
    };
    d.mcpDispatch = [](const std::string&, const orch::Principal&) {
      return std::string("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]}}");
    };
    for (const char* h : kHosts) d.hosts.add(h, singleShot(h));
    d.hosts.fabric = [this](const std::vector<std::string>& hl, const std::string& ins, const std::string& inp,
                            std::string& out, std::string& err, const agent::HeadTools& ht,
                            orch::TurnSpend* spend,
                            const std::function<void(const std::string&, const std::string&)>& notify) {
      return providers::runFabricLoop(pd, hl, ins, inp, out, err, ht, spend, notify);
    };
    d.hosts.fabricSupports = [](const std::string& h) { return providers::fabricSupports(h); };
    d.hosts.parked = [this](const std::string& h, providers::HostPark* why) {
      return providers::hostParked(pd, h, why);
    };
    d.hosts.failed = [this](const std::string& h, orch::StepErr k, int status) {
      providers::noteHostFailed(pd, h, k, status);
    };
    d.hosts.answered = [](const std::string& h) { providers::unparkHost(h); };
    eng.reset(new TurnEngine(std::move(d)));
  }

  agent::ProviderTurnFn singleShot(const std::string& host) {
    return [this, host](std::string&, const std::string&, const std::string&, std::string& out, std::string& err,
                        const agent::HeadTools*, orch::TokenUsage*) {
      singleShotAttempts[host]++;
      const std::string e = singleShotErr[host];
      if (!e.empty()) {
        err = e;
        return false;
      }
      out = "{\"reply\":\"done\",\"memory\":\"\",\"ask\":\"\"}";
      return true;
    };
  }

  // The bench's PROVFAULT: every request to the provider's API host is answered locally
  // with the shape's status and body, at the transport's seat (the fabric path only: the
  // single-shot adapters are scripted by their error line).
  void armFault(const Shape& sh) {
    pd.http = &scripted;
    providers::setTestStatusOverride(sh.apiHost, sh.status, sh.body);
    singleShotErr[sh.host] = sh.errLine;
  }

  // What the provider answers next, on whichever path the turn takes.
  void refuseNext(const Shape& sh) {
    if (fabric) wire.http.script.push_back({sh.apiHost, "", sh.status, sh.body});
    singleShotErr[sh.host] = sh.errLine;
  }
  void serveNext(const std::string& host) {
    if (fabric) wire.http.script.push_back({apiHostOf(host), "", 200, finalBody(host)});
    singleShotErr[host].clear();
  }

  // Requests the provider received: the fabric's wire and the single-shot adapter.
  int requestsTo(const std::string& host) const {
    int n = 0;
    for (const auto& req : wire.http.seen) n += req.host == apiHostOf(host) ? 1 : 0;
    auto it = singleShotAttempts.find(host);
    return n + (it == singleShotAttempts.end() ? 0 : it->second);
  }
  // Scripted answers nobody asked for (a request that should have gone did not).
  size_t unusedScript() const { return wire.http.script.size() - wire.http.idx; }

  void turn(const char* text = "hi") { eng->handleMessage(text, "Roy", "1001"); }
  const std::string& last() const {
    static const std::string none;
    return delivered.empty() ? none : delivered.back();
  }
};

std::string labelOf(const std::string& host) {
  const orch::ProviderSlot* ps = orch::findProviderSlot(host.c_str());
  return ps ? std::string(ps->label) : host;
}

// E2-COPYA: the notice in the one cause decision's words (billing_refusal.h refusalNotice): "out of credit" only at
// HTTP 402; a 403 with no cause is a key or a model. `status` -1: the case does not say.
void assertNotice(const ParkRig& r, const std::string& host, const char* what, bool key = false, int status = -1) {
  const std::string& t = r.last();
  const std::string msg = std::string(what) + ": " + t;
  TEST_ASSERT_TRUE_MESSAGE(t.find("That didn't finish - " + labelOf(host) + " ") != std::string::npos, msg.c_str());
  if (key) {
    const bool k = t.find("refused the key. Update the key under Assistant > Models.") != std::string::npos;
    const bool km = t.find("is refusing this access key or the AI model picked for it. Check both") != std::string::npos;
    TEST_ASSERT_TRUE_MESSAGE(status == 401 ? k : status == 403 ? km : (k || km), msg.c_str());
  } else {
    const bool credit = t.find("is out of credit. Add credit on their website.") != std::string::npos;
    const bool limit = t.find("is refusing this account, usually for its credit or a limit set on it. Check the account "
                              "on their website.") != std::string::npos;
    TEST_ASSERT_TRUE_MESSAGE(status == 402 ? credit : status > 0 ? limit : (credit || limit), msg.c_str());
  }
  TEST_ASSERT_TRUE_MESSAGE(t.find("Your message was not answered.") != std::string::npos, msg.c_str());
  // No raw provider line ("messages HTTP 401: ...") and no "ask again": it comes back the same.
  TEST_ASSERT_TRUE_MESSAGE(t.find("HTTP") == std::string::npos, msg.c_str());
  TEST_ASSERT_TRUE_MESSAGE(t.find("ask again") == std::string::npos, msg.c_str());
}

void assertShortAnswer(const ParkRig& r, const char* what, bool key = false, const std::string& host = "") {
  const std::string& t = r.last();
  const std::string msg = std::string(what) + ": " + t;
  TEST_ASSERT_TRUE_MESSAGE(t.rfind("Not answered: ", 0) == 0, msg.c_str());
  if (key) {   // a 401's words, or a 403's (a key or a model: the one cause decision)
    const std::string keyW = "Not answered: the access key for " + labelOf(host) +
                             " still needs replacing on the device's web page under Assistant > Models.";
    const std::string keyOrModel = "Not answered: " + labelOf(host) +
                                   " is still refusing this access key or the AI model picked for it. Check both on "
                                   "the device's web page under Assistant > Models.";
    TEST_ASSERT_TRUE_MESSAGE(t == keyW || t == keyOrModel, msg.c_str());
    return;
  }
  TEST_ASSERT_TRUE_MESSAGE(isShortCreditAnswer(t), msg.c_str());
  TEST_ASSERT_FALSE_MESSAGE(hasNoticeWords(t), msg.c_str());
}

}  // namespace

void setUp() { LogCapture::install(); }
void tearDown() {
  agent::hlog::setSink(nullptr);
  providers::clearHostParks();
  providers::clearTestStatusOverride();
}

// The class, over every recorded refusal shape on both head paths: the first message
// makes one request and tells the owner once; the next makes none and gets one short
// answer; every later message of the episode makes none and gets nothing.
static void test_every_refusal_shape_asks_once_and_tells_once() {
  int cases = 0;
  for (const Shape& sh : kShapes) {
    for (Path path : kPaths) {
      char what[160];
      snprintf(what, sizeof what, "%s, %s", sh.name, pathName(path));
      ParkRig r({sh.host}, path);
      r.refuseNext(sh);
      r.turn("storm c: reply with the single word pong");
      TEST_ASSERT_EQUAL_MESSAGE(1, r.requestsTo(sh.host), what);
      TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.delivered.size(), what);
      assertNotice(r, sh.host, what, sh.key, sh.status);
      orch::ParkEntry e[orch::ProviderPark::kMaxProviders];
      const size_t n = orch::providerPark().snapshot(e, orch::ProviderPark::kMaxProviders, r.plat.ms);
      TEST_ASSERT_EQUAL_MESSAGE(1, (int)n, what);
      TEST_ASSERT_EQUAL_MESSAGE((int)(sh.key ? orch::ParkKind::Auth : orch::ParkKind::Billing), (int)e[0].kind, what);

      r.turn("storm c probe: reply pong");
      TEST_ASSERT_EQUAL_MESSAGE(1, r.requestsTo(sh.host), what);   // zero requests to the parked provider
      TEST_ASSERT_EQUAL_MESSAGE(2, (int)r.delivered.size(), what);
      assertShortAnswer(r, what, sh.key, sh.host);

      for (int t = 0; t < 4; t++) r.turn("hello?");
      TEST_ASSERT_EQUAL_MESSAGE(1, r.requestsTo(sh.host), what);
      TEST_ASSERT_EQUAL_MESSAGE(2, (int)r.delivered.size(), what);   // told once, answered once
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.unusedScript(), what);
      if (!sh.key) {   // the storm grader's notice words: exactly one message carries them
        int notices = 0;
        for (const std::string& t : r.delivered) notices += hasNoticeWords(t) ? 1 : 0;
        TEST_ASSERT_EQUAL_MESSAGE(1, notices, what);
      }
      cases++;
    }
  }
  printf("property: %d (refusal shape, head path) cases: 1 request, 1 notice, 1 short answer, then silence\n",
         cases);
}

// CUM-759, case by case: every refused-key shape (401 and 403 on each provider) on
// every head path is one request, then nothing but the notice and one short answer over
// five more messages. Every case is run and every failing one is named (the property
// above stops at the first).
static void test_every_key_refusal_on_every_path_is_one_request_then_quiet() {
  std::string failed;
  int cases = 0;
  for (const Shape& sh : kShapes) {
    if (!sh.key) continue;
    for (Path path : kPaths) {
      ParkRig r({sh.host}, path);
      r.refuseNext(sh);
      r.turn("first");
      for (int t = 0; t < 5; t++) {
        r.refuseNext(sh);   // whatever is asked keeps refusing (a request here is the bug)
        r.turn("again");
      }
      const int requests = r.requestsTo(sh.host);
      const int messages = (int)r.delivered.size();
      const bool shortOk = messages >= 2 && (r.delivered[1].find("still needs replacing on the device's web page under "
                                                                  "Assistant > Models.") != std::string::npos ||
                                             r.delivered[1].find("still refusing this access key or the AI model") !=
                                                 std::string::npos);
      if (requests != 1 || messages != 2 || !shortOk) {
        char line[160];
        snprintf(line, sizeof line, "[%s, %s: %d requests, %d messages] ", sh.name, pathName(path), requests,
                 messages);
        failed += line;
      }
      cases++;
    }
  }
  TEST_ASSERT_EQUAL(18, cases);
  TEST_ASSERT_TRUE_MESSAGE(failed.empty(), failed.c_str());
}

// The rest of the episode, out of credit and for a refused key: the timed re-check is
// the one request (refused again: no word, since the owner was told and answered), an
// answer ends the episode (the next refusal is a new episode, told once again), and a
// new key is a new start (asked at once).
static void recheckLifecycle(const Shape& sh, Path path) {
  char what[96];
  snprintf(what, sizeof what, "%s, %s", sh.name, pathName(path));
  const std::string host = sh.host;
  ParkRig r({host}, path);
  r.refuseNext(sh);
  r.turn();
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)r.delivered.size(), what);

  r.plat.ms += providers::kParkProbeMs - 60000;   // a minute before the re-check
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(1, r.requestsTo(host), what);
  r.plat.ms += 60000;   // the re-check is due: one request, refused again, re-parked quietly
  r.refuseNext(sh);
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(2, r.requestsTo(host), what);
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)r.delivered.size(), what);
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(2, r.requestsTo(host), what);   // parked for another whole wait

  r.plat.ms += providers::kParkProbeMs;   // fixed at the provider: the re-check is answered
  r.serveNext(host);
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(3, r.requestsTo(host), what);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("done", r.last().c_str(), what);
  r.refuseNext(sh);   // refused again: a new episode, told once again
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(4, r.requestsTo(host), what);
  assertNotice(r, host, what, sh.key, sh.status);
  r.turn();
  assertShortAnswer(r, what, sh.key, host);
  TEST_ASSERT_EQUAL_MESSAGE(4, r.requestsTo(host), what);

  r.cfg.keys[host] = "sk-new-" + host;   // a new key: a new start, asked at once
  r.refuseNext(sh);
  r.turn();
  TEST_ASSERT_EQUAL_MESSAGE(5, r.requestsTo(host), what);
  assertNotice(r, host, what, sh.key, sh.status);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.unusedScript(), what);
}

static void test_recheck_is_the_only_request_and_an_answer_ends_the_episode() {
  for (const char* host : kHosts) {
    for (int key = 0; key < 2; key++) {
      const Shape* sh = nullptr;
      for (const Shape& s : kShapes)
        if (std::string(s.host) == host && s.key == (key == 1) && !sh) sh = &s;
      for (Path path : kPaths) recheckLifecycle(*sh, path);
    }
  }
}

// A refusal the nightly upkeep met (a quiet turn holds its words and takes no latch)
// is told by the next attended message, with no request: the notice, not the short
// answer, because the owner has not heard of it yet.
static void test_a_refusal_met_at_night_is_told_by_the_next_message_without_a_request() {
  for (Path path : kPaths) {
    ParkRig r({"anthropic"}, path);
    r.refuseNext(kShapes[0]);
    r.eng->injectScheduledTurn("1001", "dream", "Dream", "dream", true);
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(0, (int)r.delivered.size());   // nothing at night
    r.turn("morning");
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    assertNotice(r, "anthropic", pathName(path));
    r.turn("hello?");
    assertShortAnswer(r, pathName(path));
    r.eng->injectScheduledTurn("1001", "routine", "Routine", "r1", false);   // a routine is refused quietly too
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
  }
}

// Routines meet the park first: the first routine carries the notice, later ones say
// nothing and send nothing, and the owner's own next message still gets the short
// answer (a routine never takes it).
static void test_routines_carry_the_notice_never_the_short_answer() {
  for (Path path : kPaths) {
    ParkRig r({"openai"}, path);
    r.refuseNext(kShapes[3]);
    r.eng->injectScheduledTurn("1001", "check the weather", "Morning", "r1", false);
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    assertNotice(r, "openai", pathName(path));
    for (int t = 0; t < 3; t++) r.eng->injectScheduledTurn("1001", "check the weather", "Morning", "r1", false);
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    r.turn("anything new?");
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
    assertShortAnswer(r, pathName(path));
    r.turn("hello?");
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
  }
}

// Every keyed host closed (two out of credit; one out of credit and one with a refused
// key): no request to either; the owner heard of both in one message. One out of
// credit and one paused: no request to either.
static void test_every_keyed_host_closed_sends_nothing() {
  {
    ParkRig r({"anthropic", "openai"}, Path::Fabric);
    r.refuseNext(kShapes[0]);   // anthropic refuses, the round moves to openai, which refuses too
    r.refuseNext(kShapes[3]);
    r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    for (int t = 0; t < 3; t++) r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_TRUE(LogCapture::contains("fabric: every host is parked or paused - no request"));
    // Both providers were told, in the one message of the turn that met them: the
    // notice names OpenAI (the turn ended there) and carries Anthropic's credit line.
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("OpenAI is refusing this account") != std::string::npos,
                             r.delivered[0].c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("Anthropic: Check the account on their website.") != std::string::npos,
                             r.delivered[0].c_str());
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());   // then one short answer, then nothing
    TEST_ASSERT_FALSE_MESSAGE(hasNoticeWords(r.delivered[1]), r.delivered[1].c_str());
  }
  {
    ParkRig r({"anthropic", "openai"}, Path::Fabric);
    const Shape* openaiKey = nullptr;
    for (const Shape& s : kShapes)
      if (std::string(s.name) == "openai key 401") openaiKey = &s;
    r.refuseNext(kShapes[0]);   // anthropic out of credit, the round moves to openai: a refused key
    r.refuseNext(*openaiKey);
    r.turn();
    for (int t = 0; t < 3; t++) r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("OpenAI refused the key") != std::string::npos, r.delivered[0].c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("Anthropic: Check the account on their website.") != std::string::npos,
                             r.delivered[0].c_str());
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
  }
  {   // the other way round: a refused key held at the switch, the turn ends out of credit
    ParkRig r({"anthropic", "openai"}, Path::Fabric);
    const Shape* antKey = nullptr;
    for (const Shape& s : kShapes)
      if (std::string(s.name) == "anthropic key 401") antKey = &s;
    r.refuseNext(*antKey);
    r.refuseNext(kShapes[3]);
    r.turn();
    r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(1, r.requestsTo("openai"));
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("OpenAI is refusing this account") != std::string::npos,
                             r.delivered[0].c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.delivered[0].find("Anthropic: Update the key under Assistant > Models.") !=
                                 std::string::npos,
                             r.delivered[0].c_str());
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
  }
  {
    ParkRig r({"anthropic", "openai"}, Path::Fabric);
    orch::providerPark().pause("openai", orch::kPauseOwner);
    r.refuseNext(kShapes[0]);
    r.turn();
    r.turn();
    r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(0, r.requestsTo("openai"));
    TEST_ASSERT_EQUAL(2, (int)r.delivered.size());
    orch::providerPark().resume("openai", orch::kPauseOwner);
  }
}

// Counter-tests. Another open provider still answers every message (the parked one is
// skipped, not the turn), out of credit or with a refused key, and a provider whose
// key was refused is asked at once when its key changes (and answers).
static void test_an_open_provider_answers_and_a_new_key_is_asked_at_once() {
  for (int key = 0; key < 2; key++) {
    ParkRig r({"anthropic", "mistral"}, Path::Fabric);
    const Shape* refusal = &kShapes[0];
    for (const Shape& s : kShapes)
      if (key && std::string(s.name) == "anthropic key 401") refusal = &s;
    r.refuseNext(*refusal);
    r.serveNext("mistral");
    r.turn();
    for (int t = 0; t < 3; t++) {
      r.serveNext("mistral");
      r.turn();
    }
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL(4, r.requestsTo("mistral"));
    TEST_ASSERT_EQUAL_STRING("done", r.last().c_str());
  }
  for (Path path : kPaths) {
    ParkRig r({"anthropic"}, path);
    const Shape* refusal = nullptr;
    for (const Shape& s : kShapes)
      if (std::string(s.name) == "anthropic key 401") refusal = &s;
    r.refuseNext(*refusal);
    r.turn();
    r.turn();
    TEST_ASSERT_EQUAL(1, r.requestsTo("anthropic"));
    r.cfg.keys["anthropic"] = "sk-fixed-ant";
    r.serveNext("anthropic");
    r.turn();
    TEST_ASSERT_EQUAL(2, r.requestsTo("anthropic"));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("done", r.last().c_str(), pathName(path));
    TEST_ASSERT_EQUAL(0, (int)r.unusedScript());
  }
}

// What the owner's six messages of one refusal episode left on both surfaces: one reply to
// the first (the notice), one to the second (the short answer), silence after, and a history
// row for exactly each message that went out.
static void assertEpisodeSurfaces(ParkRig& r, const char* what) {
  for (int msg = 0; msg < 6; msg++) {
    const size_t before = r.delivered.size();
    r.turn(msg == 0 ? "storm c: reply with the single word pong" : "storm c probe: reply pong");
    TEST_ASSERT_EQUAL_MESSAGE(msg < 2 ? 1 : 0, (int)(r.delivered.size() - before), what);
    TEST_ASSERT_EQUAL_MESSAGE((int)r.delivered.size(), (int)r.rows.size(), what);
  }
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)r.rows.size(), what);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(r.delivered[0].c_str(), r.rows[0].c_str(), what);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(r.delivered[1].c_str(), r.rows[1].c_str(), what);
}

// The episode's rows hold the notice once, the short answer once, and (out of credit) the
// storm grader's notice words in one row only.
static void assertEpisodeRows(const ParkRig& r, bool key, const char* what) {
  int noticeRows = 0, shortRows = 0, wordRows = 0;
  for (const std::string& t : r.rows) {
    noticeRows += t.rfind("That didn't finish - ", 0) == 0 ? 1 : 0;
    shortRows += t.rfind("Not answered: ", 0) == 0 ? 1 : 0;
    wordRows += hasNoticeWords(t) ? 1 : 0;
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, noticeRows, what);
  TEST_ASSERT_EQUAL_MESSAGE(1, shortRows, what);
  if (!key) TEST_ASSERT_EQUAL_MESSAGE(1, wordRows, what);
}

// Storm leg c, the owner's two messages of one refusal episode (the message, then the fresh
// probe), on BOTH owner surfaces: what the sink delivered and the assistant rows the history
// holds. Lane N429: the bench read four notice rows and four short-answer rows out of one
// quota-429 episode while the device's own console showed one send of each. Every message the
// owner sends is answered by at most one message, every message that goes out is exactly one
// history row (never fewer: the unarmed owner reads rows; never more), and the notice words
// reach the owner in one message of the whole episode - for every recorded refusal shape, on
// every head path, with the refusal armed the way the bench arms it (PROVFAULT at the
// transport's seat) as well as scripted per request.
static void test_every_refusal_is_one_message_and_one_row_per_owner_message() {
  int cases = 0;
  for (const Shape& sh : kShapes) {
    for (Path path : kPaths) {
      for (int armed = 0; armed < 2; armed++) {
        if (armed && path != Path::Fabric) continue;   // PROVFAULT is the wire's: fabric only
        char what[160];
        snprintf(what, sizeof what, "%s, %s%s", sh.name, pathName(path), armed ? ", PROVFAULT" : "");
        ParkRig r({sh.host}, path);
        if (armed) r.armFault(sh);
        else r.refuseNext(sh);
        assertEpisodeSurfaces(r, what);
        // the armed refusal really was the answer (one request, then the park), so the
        // run above is the bench's episode and not a quiet counterfeit of it
        if (armed) TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.scripted.answered(), what);
        assertEpisodeRows(r, sh.key, what);
        cases++;
      }
    }
  }
  printf("property: %d (refusal shape, head path, arming) cases: one message and one row per owner message\n",
         cases);
}

// The same two surfaces for the refusals that are NOT parked: a rate limit, an overloaded
// provider, a server error and a request the provider will not read fail the turn with no
// latch, so every owner message is answered by exactly one message and one history row (a
// retry or a failover inside the turn is never a second message to the owner).
static void test_an_unparked_failure_is_one_message_and_one_row_per_owner_message() {
  struct Failure {
    const char* name;
    int status;
    const char* body;
    const char* errLine;
  };
  const Failure kFailures[] = {
      {"rate limit 429", 429,
       "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"Rate limit reached for requests\"}}",
       "messages HTTP 429: Rate limit reached for requests"},
      {"overloaded 529", 529, "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}",
       "messages HTTP 529: Overloaded"},
      {"server error 500", 500, "{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"message\":\"Internal error\"}}",
       "messages HTTP 500: Internal error"},
      {"bad request 400", 400,
       "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"messages.1.content: unexpected field\"}}",
       "messages HTTP 400: messages.1.content: unexpected field"},
  };
  int cases = 0;
  for (const Failure& f : kFailures) {
    for (Path path : kPaths) {
      char what[160];
      snprintf(what, sizeof what, "%s, %s", f.name, pathName(path));
      ParkRig r({"anthropic"}, path);
      for (int copies = 0; copies < 16; copies++)
        if (r.fabric) r.wire.http.script.push_back({"api.anthropic.com", "", f.status, f.body});
      r.singleShotErr["anthropic"] = f.errLine;
      for (int msg = 0; msg < 3; msg++) {
        const size_t before = r.delivered.size();
        r.turn("storm d: reply with the single word pong");
        TEST_ASSERT_EQUAL_MESSAGE(1, (int)(r.delivered.size() - before), what);
        TEST_ASSERT_EQUAL_MESSAGE((int)r.delivered.size(), (int)r.rows.size(), what);
      }
      TEST_ASSERT_EQUAL_STRING_MESSAGE(r.delivered.back().c_str(), r.rows.back().c_str(), what);
      cases++;
    }
  }
  printf("property: %d (failure kind, head path) cases: one message and one row per owner message\n", cases);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_refusal_shape_asks_once_and_tells_once);
  RUN_TEST(test_every_key_refusal_on_every_path_is_one_request_then_quiet);
  RUN_TEST(test_recheck_is_the_only_request_and_an_answer_ends_the_episode);
  RUN_TEST(test_a_refusal_met_at_night_is_told_by_the_next_message_without_a_request);
  RUN_TEST(test_routines_carry_the_notice_never_the_short_answer);
  RUN_TEST(test_every_keyed_host_closed_sends_nothing);
  RUN_TEST(test_an_open_provider_answers_and_a_new_key_is_asked_at_once);
  RUN_TEST(test_every_refusal_is_one_message_and_one_row_per_owner_message);
  RUN_TEST(test_an_unparked_failure_is_one_message_and_one_row_per_owner_message);
  return UNITY_END();
}
