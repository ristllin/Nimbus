#include <ArduinoJson.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/reply_text.h"
#include "nimbus/orch/seam_meter.h"   // meterSubAnswer - a sub's spend (lane DEF)
#include "helper_parts.h"
#include "wire.h"

// openai_compat - a PORTABLE synchronous sub-session over the OpenAI
// chat-completions dialect for ANY compatible endpoint, parameterized by
// host/basePath/key/model (not the pd.custom* closures), so several such
// providers run at once. Backs the Z.ai (GLM) and Cumulo router device adapters.
// A generic proxy exposes a synchronous completion, not an async agent harness,
// so dispatch runs inline and caches; poll returns immediately.
namespace agent {
namespace providers {

using wire::exchange;
using wire::serializeBody;

namespace {
struct CompatSlot {
  // The dispatcher writes at most 72 bytes of job id (outJobId), so a slot keeps no more
  // (lane DEF: 192 B of static RAM back across the eight slots).
  char jobId[72];
  std::string reply;
  bool used;
  uint8_t cut;   // bytes at the end of `reply` that say why the answer is not whole
};
// One slot per possible in-flight sub-agent (kAgentMaxJobs = 6) plus headroom, so
// a full fan-out of zai/cumulo subs whose replies are not yet polled never evicts
// an un-polled result. Proxy jobs are short-lived; dispatch prefers a free slot
// and only round-robin-evicts when every slot still holds an unpolled reply.
static CompatSlot s_slots[8];
static int s_next = 0;

CompatSlot* findSlot(const char* jobId) {
  for (CompatSlot& s : s_slots)
    if (!s.used && s.jobId[0] && strcmp(s.jobId, jobId) == 0) return &s;
  return nullptr;
}

// Pick a slot to write: a free one (never used, or already drained) if any, else
// the round-robin oldest (last resort, only when all slots hold unpolled replies).
CompatSlot& claimSlot() {
  const int n = (int)(sizeof(s_slots) / sizeof(s_slots[0]));
  for (int i = 0; i < n; ++i)
    if (s_slots[i].used || s_slots[i].jobId[0] == 0) return s_slots[i];
  CompatSlot& s = s_slots[s_next];
  s_next = (s_next + 1) % n;
  return s;
}

// Build the request for the endpoint's wire: sets `path` + response `filter`, and
// returns the serialized body. OpenAI/Mistral use chat-completions; Anthropic uses
// Messages (system is top-level, max_tokens required, the reply is its text blocks in
// order).
std::string buildCompatRequest(const CompatEndpoint& ep, const Directive& d,
                               const std::string& sysText, std::string& path,
                               JsonDocument& filter) {
  JsonDocument doc;
  doc["model"] = ep.model;
  const char* instr = d.instruction ? d.instruction : "";
  if (ep.wire == CompatWire::AnthropicMessages) {
    path = ep.basePath + "/messages";
    doc["max_tokens"] = helperparts::answerRoom(d, ep.model, compatSubDeadlineMs(ep));
    doc["system"] = sysText;
    JsonObject u = doc["messages"].to<JsonArray>().add<JsonObject>();
    u["role"] = "user";
    helperparts::putContent(u, d, instr, helperparts::Wire::Anthropic);
    JsonObject blk = filter["content"].add<JsonObject>();   // every block: type + text
    blk["type"] = true;
    blk["text"] = true;
    filter["stop_reason"] = true;
  } else {
    path = ep.basePath + "/chat/completions";
    JsonArray msgs = doc["messages"].to<JsonArray>();
    JsonObject sys = msgs.add<JsonObject>();
    sys["role"] = "system";
    sys["content"] = sysText;
    JsonObject u = msgs.add<JsonObject>();
    u["role"] = "user";
    helperparts::putContent(u, d, instr, helperparts::Wire::Chat);
    // CUM-544: a Z.ai sub-agent carries the same bounded reasoning effort as the
    // Z.ai head - glm-5.x always reasons and otherwise outruns its 50 s dispatch.
    if (!ep.reasoningEffort.empty()) doc["reasoning_effort"] = ep.reasoningEffort;
    filter["choices"][0]["message"]["content"] = true;
    filter["choices"][0]["finish_reason"] = true;
  }
  filter["error"]["message"] = true;
  filter["usage"] = true;   // lane DEF: the run's billed usage (the spend ceiling)
  return serializeBody(doc);
}

// The whole sub runs inside one blocking POST, bounded by this read deadline. A
// Z.ai sub (direct, or the router's zai upstream at /router/zai) keeps the Z.ai
// budget, under its ~60 s gateway cut; every other upstream gets the 120 s the
// OpenAI and Anthropic paths use. At 30 s a router sub on gpt-5.6 timed out on a
// 120-word brief while the same brief passed on the retry (hosted v4.5.11,
// 13 Oct 2026): the same field lesson as OAI_TIMEOUT_MS in openai.cpp.
constexpr uint32_t kCompatTimeoutMs = 120000;
}  // namespace

uint32_t compatSubDeadlineMs(const CompatEndpoint& ep) {
  const bool zai = (ep.backendTag && strcmp(ep.backendTag, "zai") == 0) ||
                   ep.basePath == "/router/zai" || ep.basePath.rfind("/router/zai/", 0) == 0;
  return zai ? kZaiHeadTimeoutMs : kCompatTimeoutMs;
}

namespace {

// The FabricErr for an HTTP answer that is not a 200. A 429 names its window when
// the error text does (CUM-465).
FabricErr compatHttpErr(int code, const Directive& d, const JsonDocument& out,
                        const char* backendTag) {
  // A router refusal names its reason: only its park_auth reasons are about the key.
  std::string said;
  serializeJson(out, said);
  const nimbus::orch::RouterAnswer router = nimbus::orch::readRouterAnswer(said);
  const bool routerSaysNotTheKey = router.row && router.action() != nimbus::orch::RouterAction::ParkAuth;
  if ((code == 401 || code == 403) && !routerSaysNotTheKey) return FabricErr::Auth;
  if (d.shortOfCredit) *d.shortOfCredit = router.action() == nimbus::orch::RouterAction::RetryCapped;
  if (code == 429) return wire::rateLimitedByText(d, backendTag, out["error"]["message"] | "");
  hlog::logf("%s: HTTP %d", backendTag, code);
  return wire::subHttpErr(code);
}

// The model's name in the books. Over the router it carries its upstream ("anthropic/claude-haiku-5-5"): bare it reads as
// OpenAI's and costs that provider's dearest price (lane E2-CUM1). The earlier engine's board image books as before.
std::string billedModel(const CompatEndpoint& ep, const std::string& path) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  return nimbus::orch::seamRouteFor(ep.host, path.c_str(), ep.model.c_str()).model;
#else
  (void)path;
  return ep.model;
#endif
}
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
constexpr const char* kNoWeb = agent::plain::texts::device_notes::kHelperNoWeb;
#else
constexpr char kNoWeb[] = "";
#endif
}  // namespace

FabricErr openaiCompatDispatch(const ProviderDeps& pd, const CompatEndpoint& ep,
                               const Directive& d, char outJobId[72]) {
  if (!ep.host || !*ep.host || ep.model.empty()) return FabricErr::BadRequest;
  const char* backendTag = ep.backendTag ? ep.backendTag : "compat";
  const bool anthropic = (ep.wire == CompatWire::AnthropicMessages);
  const std::string sysText = std::string("You are an autonomous ") +
                              (d.category ? d.category : "ops") +
                              " agent. Complete the task and reply with the final result only." + kNoWeb;

  std::string path;
  JsonDocument filter;
  std::string body = buildCompatRequest(ep, d, sysText, path, filter);
  BodySplices splices;
  if (!helperparts::splice(body, d, splices)) return FabricErr::BadRequest;

  std::vector<std::pair<std::string, std::string>> headers;
  if (!ep.key.empty()) headers.push_back({"Authorization", "Bearer " + ep.key});
  headers.push_back({"Content-Type", "application/json"});
  // The Anthropic Messages wire requires a version header. A router that proxies
  // on the native wire adds it, but sending it is harmless there and correct if
  // the endpoint is Anthropic directly.
  if (anthropic) headers.push_back({"anthropic-version", "2023-06-01"});

  JsonDocument out;
  const uint32_t answerMs = compatSubDeadlineMs(ep);
  const uint32_t deadlineMs = answerMs + helperparts::uploadMs(splices);   // on top: it takes none of the answer's time
  wire::addRoutedDeadline(headers, path, answerMs);
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  const size_t requestChars = helperparts::requestChars(body, splices);
  int code = exchange(pd, ep.host, ep.port, ep.tls, "POST", path, std::move(headers),
                      std::move(body), deadlineMs, out, filter, nullptr, &splices);
  // The sub runs INSIDE this POST: a cut after it went out may have started it.
  if (code <= 0) return wire::subTransportErr(pd, t0, deadlineMs);
  if (code != 200) return compatHttpErr(code, d, out, backendTag);
  // The content may be a chunk list (a reasoning model's thinking, then its text).
  std::string cut;
  std::string reply = helperparts::answerOf(d, out, anthropic, cut);
  // Lane DEF: the run billed whatever it returned, so it is metered before any check.
  nimbus::orch::meterSubAnswer(backendTag, billedModel(ep, path).c_str(),
                               out["usage"].as<ArduinoJson::JsonVariantConst>(), requestChars,
                               reply.size(), 0);
  if (reply.empty() && cut.empty()) return FabricErr::ParseFail;

  char id[24];
  snprintf(id, sizeof(id), "%08lx", (unsigned long)(pd.nowMs ? pd.nowMs() : 0));
  snprintf(outJobId, 72, "%s:%s", backendTag, id);
  CompatSlot& slot = claimSlot();
  strncpy(slot.jobId, outJobId, sizeof(slot.jobId) - 1);
  slot.jobId[sizeof(slot.jobId) - 1] = 0;
  slot.reply = reply + cut;
  slot.cut = (uint8_t)cut.size();
  slot.used = false;
  hlog::logf("%s: completed %s (%u chars)", backendTag, id, (unsigned)reply.length());
  return FabricErr::Ok;
}

FabricErr openaiCompatPoll(const ProviderDeps& pd, const char* backendTag, const char* jobId,
                           ResultEnvelope& env) {
  (void)pd;
  strncpy(env.jobId, jobId, sizeof(env.jobId) - 1);
  env.jobId[sizeof(env.jobId) - 1] = 0;
  strncpy(env.backend, backendTag, sizeof(env.backend) - 1);
  env.backend[sizeof(env.backend) - 1] = 0;
  CompatSlot* slot = findSlot(jobId);
  if (!slot) return FabricErr::NotFound;
  helperparts::putAnswer(env, slot->reply, slot->cut);
  slot->used = true;
  slot->reply.clear();
  slot->jobId[0] = 0;
  return FabricErr::Ok;
}

FabricErr openaiCompatCancel(const ProviderDeps& pd, const char* jobId) {
  (void)pd;
  CompatSlot* slot = findSlot(jobId);
  if (slot) {
    slot->used = true;
    slot->reply.clear();
    slot->jobId[0] = 0;
  }
  return FabricErr::Ok;
}

}  // namespace providers
}  // namespace agent
