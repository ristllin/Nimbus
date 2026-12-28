#pragma once
// search_run.h - INTERNAL: what OpenAI's and Anthropic's own web search share (lane E2-ABL1, design v6.5.0 B4): the
// time limit, a refusal's code, what one answered or unanswered request counts, and the digest. The two request forms
// stand beside each provider's other calls (openai.cpp, anthropic.cpp). Engine 2 and the host only.
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/router_refusals.h"
#include "nimbus/orch/seam_meter.h"
#include "wire.h"

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
namespace agent {
namespace providers {
namespace searchrun {

inline constexpr uint32_t kTimeoutMs = 60000;
inline constexpr char kField[] = "search_query";   // the body part's name in the log

// One request on its way: whose key pays (the meter's provider), over which row, how large, since when.
struct Run {
  const ProviderDeps& pd;
  const nimbus::orch::AbilityRoute& route;
  size_t requestChars = 0;
  uint32_t sentAtMs = 0;
  const char* payer() const { return nimbus::orch::whoSlug(route.who); }
};

// What the refusal says of itself in a machine's words: the router's reason, else the provider's code or type.
inline std::string refusalCode(const JsonDocument& doc) {
  if (const char* reason = doc["reason"]) return reason;
  if (const char* code = doc["error"]["code"]) return code;
  return doc["error"]["type"] | "";
}

// A 200 is read on by the caller (true). Anything else is told in `res`: no answer, or none that can be used (counted
// with its cap when the request went out: the searches may have run), or a refusal with its status and code. Cumulo's own
// time limit is no answer too, with its status and code for the next row's choice; it counts nothing.
inline bool answered(const Run& run, int status, const JsonDocument& doc, websearch::Result& res) {
  namespace tr = plain::texts::tool_results;
  if (status == 200) return res.billed = true;
  if (status <= 0) {
    res.err = wire::headTransportError(run.pd, run.sentAtMs, kTimeoutMs);
    res.billed = wire::lastExchange().sentForNothing;
    res.noAnswer = !wire::lastExchange().spendFrozen;   // the spend stop answers here too
    if (res.billed) nimbus::orch::meterLostSearch(run.route);
    return false;
  }
  res.status = status;
  res.code = refusalCode(doc);
  if (nimbus::orch::routerTimedOut(res.code)) {   // ended at the time it was given, and not charged: a silence, not the account
    res.noAnswer = true;
    res.err = tr::kSearchNoAnswer;
    return false;
  }
  if (doc["reason"].is<const char*>()) res.err = std::string(tr::kCumuloRefused) + " (" + wire::oneLine(res.code) + ")";
  else   // the provider's words, but not on the key itself: a refused key's sentence repeats part of it
    res.err = wire::httpErrLine("search", status, status == 401 || status == 403 ? "" : doc["error"]["message"] | "");
  return false;
}

// The answer's words (`cut`: they ended at the output limit), its sources and its count, as the tool gives them on. No
// words: one plain line, no second try.
inline void finish(const Run& run, const JsonDocument& doc, const std::string& reply, bool cut,
                   const std::vector<websearch::Source>& sources, websearch::Result& res) {
  namespace tr = plain::texts::tool_results;
  nimbus::orch::meterSearch(run.route, doc["usage"].as<ArduinoJson::JsonVariantConst>(), run.requestChars, reply.size(),
                            res.searches);
  res.ok = !reply.empty();
  res.noAnswer = reply.empty();
  if (res.ok) res.digest = websearch::answerDigest(cut ? reply + tr::kSearchCut : reply, sources);
  else res.err = tr::kSearchNoAnswer;
}

}  // namespace searchrun
}  // namespace providers
}  // namespace agent
#endif
