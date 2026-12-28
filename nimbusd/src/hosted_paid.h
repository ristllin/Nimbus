#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>

#include "daemon_http.h"
#include "nimbus/harness/providers.h"   // kRoutedDeadlineHeader, kRoutedDeadlineSlackMs
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/spend_guard.h"   // sentWithoutAnswer
#include "posix_platform.h"

// hosted_paid - one paid request beside the chat on a hosted instance (lane E2-HST1, design v6.5.0 B4): a picture, a voice
// note heard, a reply spoken. Whose key pays and over which wire is the ability table's; here the provider's park is asked
// before anything is sent and is told what came back. What it cost and what it means for the person is the caller's.
namespace nimbusd {

inline uint32_t paidNow() { return uint32_t(vclock::steadyMs()); }

// No try of a paid request starts with less left: Cumulo is told to end it kRoutedDeadlineSlackMs earlier, and asks nobody
// in under 5 s.
inline constexpr uint32_t kPaidTryMinMs = agent::providers::kRoutedDeadlineSlackMs + 6000;

// Where those requests go, and with which key.
struct PaidDoor {
  agent::HttpTransport* http = nullptr;
  DaemonHttpTransport* own = nullptr;   // the same one when it can call back while it waits (never a test's)
  std::function<bool()> waiting;        // WaitSign; null: nobody watches
  std::string routerHost;
  std::function<std::string(nimbus::orch::Who)> key;

  bool exec(const agent::HttpRequest& r, agent::HttpResponse& resp, std::string& err) const {
    return own && waiting ? own->execWaiting(r, resp, err, waiting) : http->exec(r, resp, err);
  }
  std::string hostOf(nimbus::orch::Who w) const {
    if (w == nimbus::orch::Who::Cumulo) return routerHost;
    return w == nimbus::orch::Who::Mistral ? "api.mistral.ai" : "api.openai.com";
  }
};

// The typing sign of one Telegram chat while a paid request is out. Telegram shows one for five seconds, so another goes
// out before that ends, on a way of its own and with a short limit: a slow or failed one costs the request two seconds at
// most, never ends it, and is logged once.
class WaitSign {
 public:
  static constexpr uint32_t kEveryMs = 4000, kLimitMs = 2000;

  // `sign` sends one ("" or why not). `stop`: the daemon is told to stop, the only thing that ends the request.
  WaitSign(std::function<std::string()> sign, std::function<bool()> stop) : sign_(std::move(sign)), stop_(std::move(stop)) {}

  // Whether the request goes on.
  bool operator()() {
    if (stop_ && stop_()) return false;
    const uint32_t now = paidNow();
    if (!sign_ || now - last_ < kEveryMs) return true;
    const std::string why = sign_();
    last_ = paidNow();   // after it: a slow one is not followed by the next at once
    if (!why.empty() && !told_) std::fprintf(stderr, "[nimbusd] the typing sign was not sent: %s\n", why.c_str());
    told_ = told_ || !why.empty();
    return true;
  }

 private:
  std::function<std::string()> sign_;
  std::function<bool()> stop_;
  uint32_t last_ = paidNow();   // the turn itself showed one just before
  bool told_ = false;
};

struct PaidPost {
  std::string contentType, body;
  uint32_t timeoutMs = 0;
  size_t maxBytes = 0;   // of the answer
};

struct PaidAnswer {
  // Parked: the provider is paused, nothing was sent. NotSent: no connection. NoAnswer: it went out and may have been billed.
  // TimedOut: Cumulo ended it at the deadline it was given, and charged nothing.
  enum class End : uint8_t { Parked, NotSent, NoAnswer, TimedOut, Refused, Answered } end = End::Parked;
  agent::HttpResponse resp;
  std::string parked;            // the pause in words, one that stood before or one this refusal began
  nimbus::orch::Tried tried;     // a refusal's status and code
  bool account = false;          // the account stands in the way: the reason is the owner's to read, no other person's
  bool paused = false;           // and this refusal paused the provider: no second try goes through
};

// A refusal costs nothing. A model or a path that is not there says nothing about the account, so the park hears of the
// other ones only.
inline void paidRefused(PaidAnswer& a, const char* payer, nimbus::orch::PaidSeam seam, uint32_t keyFp) {
  namespace o = nimbus::orch;
  const o::RouterAnswer said = o::readRouterAnswer(a.resp.body);
  const bool late = o::routerTimedOut(said.reason);
  a.end = late ? PaidAnswer::End::TimedOut : PaidAnswer::End::Refused;
  a.tried.status = a.resp.status;
  a.tried.code = o::refusalCode(a.resp.body);
  // What Cumulo says of a refusal is about its account, and so is a key that is refused or may not use a model.
  const int st = a.resp.status;
  a.account = (!said.reason.empty() && !late) || st == 401 || st == 402 || st == 403;
  if (o::nextAttempt(a.tried.status, a.tried.code)) return o::providerPark().releaseProbe(payer);
  a.paused = o::providerPark().noteAnswer(payer, seam, keyFp, a.resp.status, a.resp.body, paidNow()) != o::ParkKind::None;
  a.account = a.account || a.paused;
  if (a.paused) a.parked = o::parkWords(payer, o::providerPark().peek(payer, seam, keyFp, paidNow()));
}

inline PaidAnswer postPaid(const PaidDoor& door, const nimbus::orch::AbilityRoute& route, nimbus::orch::PaidSeam seam, PaidPost post) {
  namespace o = nimbus::orch;
  PaidAnswer a;
  const char* payer = o::whoSlug(route.who);
  const std::string key = door.key(route.who);
  const uint32_t keyFp = o::parkKeyFingerprint(key);
  const o::ParkVerdict v = o::providerPark().available(payer, seam, keyFp, paidNow());
  if (!v.open) {
    a.parked = o::parkWords(payer, v);
    a.account = true;
    return a;
  }
  agent::HttpRequest r;
  r.method = "POST";
  r.host = door.hostOf(route.who);
  r.path = o::routedPath(route);
  r.headers.push_back({"Authorization", "Bearer " + key});
  r.headers.push_back({"Content-Type", post.contentType});
  r.body = std::move(post.body);
  r.timeoutMs = post.timeoutMs;
  r.maxResponseBytes = post.maxBytes;
  using agent::providers::kRoutedDeadlineSlackMs;
  if (route.who == o::Who::Cumulo && r.timeoutMs > kRoutedDeadlineSlackMs)
    r.headers.push_back({agent::providers::kRoutedDeadlineHeader, std::to_string(r.timeoutMs - kRoutedDeadlineSlackMs)});
  std::string err;
  if (!door.exec(r, a.resp, err) || a.resp.status == 0) {
    o::providerPark().noteFailure(payer, paidNow());
    a.end = o::sentWithoutAnswer(a.resp.status, err) ? PaidAnswer::End::NoAnswer : PaidAnswer::End::NotSent;
    return a;
  }
  if (a.resp.status < 200 || a.resp.status >= 300) {
    paidRefused(a, payer, seam, keyFp);
    return a;
  }
  o::providerPark().noteSuccess(payer, seam);
  a.end = PaidAnswer::End::Answered;
  return a;
}

}  // namespace nimbusd
