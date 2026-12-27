#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "daemon_http.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/spend_guard.h"   // sentWithoutAnswer
#include "posix_platform.h"

// hosted_paid - one paid request beside the chat on a hosted instance (lane E2-HST1, design v6.5.0 B4): a picture, a voice
// note heard, a reply spoken. Whose key pays and over which wire is the ability table's; here the provider's park is asked
// before anything is sent and is told what came back. What it cost and what it means for the person is the caller's.
namespace nimbusd {

// Where those requests go, and with which key.
struct PaidDoor {
  agent::HttpTransport* http = nullptr;
  std::string routerHost;
  std::function<std::string(nimbus::orch::Who)> key;

  std::string hostOf(nimbus::orch::Who w) const {
    if (w == nimbus::orch::Who::Cumulo) return routerHost;
    return w == nimbus::orch::Who::Mistral ? "api.mistral.ai" : "api.openai.com";
  }
};

struct PaidPost {
  std::string contentType, body;
  uint32_t timeoutMs = 0;
  size_t maxBytes = 0;   // of the answer
};

struct PaidAnswer {
  // Parked: the provider is paused, nothing was sent. NotSent: no connection. NoAnswer: it went out and may have been billed.
  enum class End : uint8_t { Parked, NotSent, NoAnswer, Refused, Answered } end = End::Parked;
  agent::HttpResponse resp;
  std::string parked;            // the pause in words
  nimbus::orch::Tried tried;     // a refusal's status and code
  bool account = false;          // the account stands in the way: the reason is the owner's to read, no other person's
};

inline uint32_t paidNow() { return uint32_t(vclock::steadyMs()); }

// A refusal costs nothing. A model or a path that is not there says nothing about the account, so the park hears of the
// other ones only.
inline void paidRefused(PaidAnswer& a, const char* payer, nimbus::orch::PaidSeam seam, uint32_t keyFp) {
  namespace o = nimbus::orch;
  a.end = PaidAnswer::End::Refused;
  a.tried.status = a.resp.status;
  a.tried.code = o::refusalCode(a.resp.body);
  a.account = !o::readRouterAnswer(a.resp.body).reason.empty();   // what Cumulo says of a refusal is about its account
  if (o::nextAttempt(a.tried.status, a.tried.code)) return o::providerPark().releaseProbe(payer);
  if (o::providerPark().noteAnswer(payer, seam, keyFp, a.resp.status, a.resp.body, paidNow()) != o::ParkKind::None) a.account = true;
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
  std::string err;
  if (!door.http->exec(r, a.resp, err) || a.resp.status == 0) {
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
