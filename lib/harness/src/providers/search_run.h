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
  std::string model() const { return route.upstream.empty() ? route.model : route.upstream + "/" + route.model; }
};

// What the refusal says of itself in a machine's words: the router's reason, else the provider's code or type.
inline std::string refusalCode(const JsonDocument& doc) {
  if (const char* reason = doc["reason"]) return reason;
  if (const char* code = doc["error"]["code"]) return code;
  return doc["error"]["type"] | "";
}

// A 200 is read on by the caller (true). Anything else is told in `res`: no answer (counted with its cap when the
// request went out: the searches may have run), or a refusal with its status and code.
inline bool answered(const Run& run, int status, const JsonDocument& doc, websearch::Result& res) {
  namespace tr = plain::texts::tool_results;
  if (status == 200) return res.billed = true;
  if (status <= 0) {
    res.err = wire::headTransportError(run.pd, run.sentAtMs, kTimeoutMs);
    res.billed = wire::lastExchange().noResponse;
    res.noAnswer = !wire::lastExchange().spendFrozen;   // the spend stop answers here too
    if (res.billed) nimbus::orch::meterSearches(run.payer(), run.route.cap, run.route.unitMicroUsd);
    return false;
  }
  res.status = status;
  res.code = refusalCode(doc);
  if (doc["reason"].is<const char*>()) res.err = std::string(tr::kCumuloRefused) + " (" + wire::oneLine(res.code) + ")";
  else res.err = wire::httpErrLine("search", status, doc["error"]["message"] | "");
  return false;
}

// The answer's words, its sources and its count, as the tool gives them on. No words: one plain line, no second try.
inline void finish(const Run& run, const JsonDocument& doc, const std::string& reply,
                   const std::vector<websearch::Source>& sources, websearch::Result& res) {
  nimbus::orch::meterSubAnswer(run.payer(), run.model().c_str(), doc["usage"].as<ArduinoJson::JsonVariantConst>(),
                               run.requestChars, reply.size(), 0);
  nimbus::orch::meterSearches(run.payer(), res.searches, run.route.unitMicroUsd);
  res.ok = !reply.empty();
  res.noAnswer = reply.empty();
  if (res.ok) res.digest = websearch::answerDigest(reply, sources);
  else res.err = plain::texts::tool_results::kSearchNoAnswer;
}

}  // namespace searchrun
}  // namespace providers
}  // namespace agent
#endif
