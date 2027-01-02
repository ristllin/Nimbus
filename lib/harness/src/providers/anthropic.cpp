#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nimbus/harness/output_caps.h"   // the output-cap table (max_tokens, effort, retry)
#include "nimbus/harness/plain/helper_files.h"   // HelperStart::named (lane E2-ASK2)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/prompt_layout.h"  // static / summary / per-turn parts, cache points
#include "nimbus/harness/providers.h"
#include "nimbus/orch/connector_grant.h"   // a non-owner sub-agent gets its own agent (CUM-828)
#include "nimbus/orch/budget.h"       // kBudgetBytesPerToken - the fold trigger scale
#include "nimbus/orch/connectors_wire.h"  // isFileSkill - the outputs hint on file tasks
#include "nimbus/orch/compact.h"      // modelCtxTokens, ORCH_COMPACT_PROMPT (the fold round)
#include "nimbus/orch/head_loop.h"    // runHeadLoop - the portable ReAct controller
#include "nimbus/orch/mcp_oauth.h"    // pctEncode - a page cursor in a query
#include "nimbus/orch/orch_schema.h"  // ORCH_SCHEMA_BODY - the wire contract
#include "nimbus/orch/seam_meter.h"   // anthropicSessionUsage - a finished sub's spend
#include "nimbus/orch/sub_provenance.h"  // ToolTally - the sub's tools by name (CUM-824)
#include "nimbus/orch/token_usage_json.h"  // tokenUsageFromJson - per-round usage
#include "nimbus/orch/transcript.h"   // Transcript - the canonical turn record (Stage 2)
#include "image_parts.h"   // R1: the turn's photos as image parts of the seeded user message
#include "search_run.h"   // lane E2-ABL1: Anthropic's own web search (engine 2 and the host)
#include "helper_parts.h"
#include "wire.h"

// Anthropic - the PORTABLE wire half of the pre-split
// src/agent/adapters/anthropic_adapter.cpp (Stage H). Claude Managed Agents
// sub-sessions (the agent runs server-side in a managed cloud sandbox; the
// device creates the agent+environment once, then per job opens a session,
// sends one user.message, and polls the event list) + the Messages-API head
// turn (forced tool-use). Wire logic moved verbatim into std::string space over
// HttpTransport; socket/TLS mechanics live in the device transport.
//
// LIVE-GATED on device: needs the Anthropic key (web UI / NVS) + STA WiFi. The
// env/agent creation writes the antEnvId/antAgentMap caches (NVS via closures,
// with a boot-lifetime RAM copy - see AntIds below).
// Verified live 2026-10-10 (CUM-481, host harness `nimbus-lab sub`): beta header
// managed-agents-2026-04-01, the environment/agent/session bodies below, the
// session `agent` string shorthand, and the typed event poll all current.

namespace agent {
namespace providers {

// Mirror agent_config.h (the device stays authoritative for its own surfaces).
static const char* kAnthropicHost = "api.anthropic.com";   // ANTHROPIC_HOST
static const char* kAnthropicVer  = "2023-06-01";          // ANTHROPIC_VER
// Built-in agent toolset (bash, read/write/edit, glob/grep, web_fetch/search).
static const char* ANT_TOOLSET = "agent_toolset_20260401";

using wire::exchange;
using wire::makeDoc;
using wire::serializeBody;
using wire::s;

// HTTPS exchange with api.anthropic.com carrying the Managed-Agents beta headers
// (the pre-split antRequest sent the beta header on EVERY anthropic request,
// head turns included - preserved).
static const char* kBetaManagedAgents = "managed-agents-2026-04-01";
// A session's output files are listed with BOTH the Files API and the Managed
// Agents beta (the latter is what makes `scope_id` a known filter).
static const char* kBetaSessionFiles = "files-api-2025-04-14,managed-agents-2026-04-01";
// Where a managed-agent sub saves the files it builds for the owner, the line a
// file task carries, how many polls (and how long, when they come quickly) a done session
// may wait for a named file to be listed, and how long for one nobody named (see
// antFilesMayStillCome).
static const char kAntOutputsDir[] = "/mnt/session/outputs/";
static const char kAntOutputsHint[] =
    "\n\nSave each file you make for the owner under /mnt/session/outputs/ and name its "
    "path in your final message.";
static const int kAntOutputPolls = 2;
static const uint32_t kAntOutputWaitMs = 40000;
static const uint32_t kAntUnnamedWaitMs = 5000;
// The wait of lane E2-TLS1 (reviews L4, J1 to J5) and the look of lane E2-EVP1. The earlier
// engine waits only for a file the last message names, or a list that could not be read: two polls
// more, or kAntOutputWaitMs, whichever is longer (the two polls alone up to v6.2.0); and it reads the
// first page of the events at every look. It also leaves an agent as it was first made (lane E2-CON1: agentUpToDate), and
// knows an archived one by the refusal's words, at the next dispatch (lane E2-SML5: setUpNow).
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
static constexpr bool kAntNewWait = true;
#else
static constexpr bool kAntNewWait = false;
#endif
// How long an agent's update may keep the turn task waiting (review D15): the next helper tries again.
static constexpr uint32_t kAntUpdateMs = 15000;
// How many pages the device reads of one run's events (antReadRun).
static constexpr int kAntEventPages = kAntNewWait ? 10 : 1;

static int antRequest(const ProviderDeps& pd, const char* method, const std::string& path,
                      std::string body, JsonDocument& doc, const JsonDocument& filter,
                      uint32_t timeoutMs = kHeadRoundCeilingMs,
                      const char* beta = kBetaManagedAgents,
                      const BodySplices* splices = nullptr) {
  std::vector<std::pair<std::string, std::string>> headers = {
      {"x-api-key", pd.key ? pd.key("anthropic") : std::string()},
      {"anthropic-version", kAnthropicVer},
      {"anthropic-beta", beta},
      {"Content-Type", "application/json"},
  };
  // Cumulo head: reroute through /router/anthropic with the cumulo key (no-op on
  // a direct pd, so the direct wire and its tests are unchanged).
  wire::UpstreamReq req{kAnthropicHost, 443, true, path, std::move(headers)};
  wire::applyRouter(pd, "anthropic", req);
  return exchange(pd, req.host.c_str(), req.port, req.tls, method, req.path,
                  std::move(req.headers), std::move(body), timeoutMs, doc, filter, nullptr, splices);
}

// The head's beta header: the managed-agents beta every request carries, plus the
// Files API beta when a photo of the turn rides as a file reference (R1).
static const char* kBetaHeadWithFiles = "managed-agents-2026-04-01,files-api-2025-04-14";

// ---- Managed Agents sub-sessions --------------------------------------------

// The longest provider reason a log line carries (CUM-481): enough for an
// Anthropic "<type>: <message>" pair, and short enough that the longest line
// ("anthropic: create session HTTP 400: " + excerpt) still fits hlog's 192-byte
// buffer whole instead of being cut mid-reason.
static const size_t kErrExcerptMax = 150;

static bool is2xx(int code) { return code >= 200 && code < 300; }

// Ask a response filter to keep the API's error envelope
// {"type":"error","error":{"type":...,"message":...}}.
static void keepErrorEnvelope(JsonDocument& filter) {
  filter["error"]["type"] = true;
  filter["error"]["message"] = true;
}

// `text` as one printable-ASCII log fragment of at most `max` chars: control
// bytes and non-ASCII become '?', so provider or model text can never forge a
// second log line.
static std::string logSafe(std::string text, size_t max) {
  for (char& c : text)
    if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) c = '?';
  if (text.size() > max) text.resize(max);
  return text;
}

// "<error.type>: <error.message>" from an error reply, log-safe, at most
// kErrExcerptMax chars; "" when the body carried neither. The managed-agents
// error envelope names a field or a limit, not a value (and the device log
// sink still masks registered keys and Bearer tokens on top of this).
static std::string antErrExcerpt(const JsonDocument& doc) {
  std::string out = doc["error"]["type"] | "";
  const char* msg = doc["error"]["message"] | "";
  if (msg[0]) out += (out.empty() ? "" : ": ") + std::string(msg);
  return logSafe(out, kErrExcerptMax);
}

// Log one failed call and say why, in the device log's one-line shape.
static void logCallFail(const char* what, int code, const JsonDocument& doc) {
  if (code <= 0) { hlog::logf("anthropic: %s: no response", what); return; }
  const std::string why = is2xx(code) ? std::string("reply carried no id") : antErrExcerpt(doc);
  hlog::logf("anthropic: %s HTTP %d%s%s", what, code, why.empty() ? "" : ": ", why.c_str());
}

// CUM-474: ONE status -> FabricErr rule for every call of the spawn chain
// (environment, agent, session, first turn), so a 429 on any of them reaches
// the owner as a rate limit naming its window, a refused request reads as a bad
// request (retrying cannot help), and only a 5xx reads as a provider fault.
static FabricErr chainErr(const Directive& d, const char* what, int code,
                          const JsonDocument& doc) {
  logCallFail(what, code, doc);
  if (code <= 0) return FabricErr::Network;
  if (is2xx(code) || code >= 500) return FabricErr::RemoteFail;
  if (code == 429) return wire::rateLimited(d, rateLimitFromText(antErrExcerpt(doc)));
  if (code == 401 || code == 403) return FabricErr::Auth;
  if (code == 404) return FabricErr::NotFound;
  return FabricErr::BadRequest;
}

// ---- managed-agent id cache (CUM-481) ---------------------------------------
// The shared environment id and the per-model agent map ("model=agentid;...")
// persist in NVS through the ant* closures, whose setters are void. On a full
// NVS partition (CUM-479) a write is silently dropped, and the old code then
// re-read the environment id it had just "saved" to build the session body -
// sending "environment_id":"" (HTTP 400 "environment_id: value is required") -
// and re-created a provider-side environment + agent on every spawn.
//
// Now the ids live in RAM for the whole boot: loaded from NVS once, then every
// lookup reads RAM and every change goes to RAM first and is written through to
// NVS and read back. A write that did not land is logged when it happens; the
// RAM copy keeps serving it until restart. (The NVS storage itself is untouched.)
// The copy is keyed by a fingerprint of the credential it was made under, so a
// key change drops the RAM-only ids and re-reads NVS. The persisted ids are not
// keyed (unchanged from before): ids saved under an older key are reused until
// the provider answers 404, which clears them.
struct AntIds {
  bool        loaded = false;
  size_t      owner = 0;       // std::hash of the key the ids belong to
  std::string envId;
  std::string agentMap;
  bool droppedUnread = false;   // lane E2-SML5: a set-up nobody could read was dropped, once in a boot (sessionFor)
  size_t setUps[kAntNewWait ? 8 : 1] = {};   // lane E2-CON1: the set-up an agent is known to hold (agentUpToDate), this boot only
};
static AntIds& antIdStore() { static AntIds ids; return ids; }

void antForgetIds() { antIdStore() = AntIds(); }

static AntIds& antIds(const ProviderDeps& pd) {
  AntIds& ids = antIdStore();
  const size_t owner = std::hash<std::string>()(pd.key ? pd.key("anthropic") : std::string());
  if (ids.loaded && ids.owner == owner) return ids;
  ids = AntIds();
  ids.loaded = true;
  ids.owner = owner;
  ids.envId = s(pd.antEnvId);
  ids.agentMap = s(pd.antAgentMap);
  return ids;
}

// Write `v` through a void NVS setter and read it back; a write that did not
// land logs one line naming `what`, and the caller's RAM copy carries on.
static void writeThrough(const std::function<void(const std::string&)>& set,
                         const std::function<std::string()>& get, const std::string& v,
                         const char* what) {
  if (set) set(v);
  if (set && s(get) == v) return;
  hlog::logf("anthropic: %s not saved (storage full?) - kept in RAM until restart", what);
}

// "model=agentid;" map lookup, anchored at an entry start so one model name
// that ends with another can never return the wrong agent.
static std::string agentInMap(const std::string& map, const std::string& model) {
  const std::string key = model + "=";
  size_t p = 0;
  while ((p = map.find(key, p)) != std::string::npos) {
    if (p == 0 || map[p - 1] == ';') {
      size_t st = p + key.size();
      size_t e = map.find(';', st);
      return map.substr(st, (e == std::string::npos ? map.size() : e) - st);
    }
    p += key.size();
  }
  return std::string();
}

// True when a session create refused the cached environment or agent itself:
// 404 (deleted, or another account's id) or a 400 naming it archived (an
// archived env/agent can never start a session again). Live-verified bodies
// 2026-10-10: "Environment env_... is archived." / "agent agent_... is
// archived and cannot be used to create a session" / "... not found".
// The new engine reads a 400's reason from the two resources, not from its words (setUpNow).
static bool cachedIdsDead(int code, const JsonDocument& doc) {
  if (code == 404) return true;
  if (kAntNewWait || code != 400) return false;
  const char* msg = doc["error"]["message"] | "";
  return strstr(msg, " is archived") != nullptr;
}

// One create call of the spawn chain: POST `body` to `path` and return the new
// resource's id with the HTTP status; on any failure the id is "" and `err`
// holds the classified error (chainErr logged why).
struct Created {
  std::string id;
  int code = 0;
  bool deadRef = false;   // the call refused a cached id itself (cachedIdsDead)
};
// What a call is named in the log, and how long it may wait.
struct Call {
  const char* what;
  uint32_t timeoutMs;
  Call(const char* w, uint32_t t = kHeadRoundCeilingMs) : what(w), timeoutMs(t) {}
};
static Created createCall(const ProviderDeps& pd, const Directive& d, const Call& call,
                          const char* path, std::string body, FabricErr& err) {
  JsonDocument filter; filter["id"] = true; keepErrorEnvelope(filter);
  JsonDocument doc;
  Created out;
  out.code = antRequest(pd, "POST", path, std::move(body), doc, filter, call.timeoutMs);
  const char* id = doc["id"] | "";
  if (is2xx(out.code) && id[0]) out.id = id;
  else err = chainErr(d, call.what, out.code, doc);
  out.deadRef = cachedIdsDead(out.code, doc);
  return out;
}

// Lane E2-ASK2 (Y4): does this helper work in one of the owner's apps (its start names the connector)? Then it runs in a network
// that reaches that app's server and nothing else; every other helper keeps the open network and gets no app. Never both: what it
// reads in a mail could otherwise be carried out of the house. The earlier engine, and a start over the router, are as they were.
static bool worksInApp(const ProviderDeps& pd, const Directive& d) {
  return kAntNewWait && !pd.routerBase && d.files && d.files->named.is == plain::HelperNamed::Is::Connector;
}

// The cloud environment, created once and cached: the open one (network egress for the web tools), and behind a comma the closed
// one of the helpers that work in an app. "" + `err` on failure.
static std::string envFor(const ProviderDeps& pd, const Directive& d, AntIds& ids,
                          FabricErr& err) {
  const bool closed = worksInApp(pd, d);
  const size_t comma = std::min(ids.envId.find(','), ids.envId.size());
  const std::string open = ids.envId.substr(0, comma);
  const std::string have = closed ? ids.envId.substr(std::min(comma + 1, ids.envId.size())) : open;
  if (!have.empty()) return have;
  std::string body;
  {
    JsonDocument doc;
    doc["name"] = closed ? "nimbus-env-apps" : "nimbus-env";
    JsonObject cfg = doc["config"].to<JsonObject>();
    cfg["type"] = "cloud";
    cfg["networking"]["type"] = closed ? "limited" : "unrestricted";
    if (closed) cfg["networking"]["allow_mcp_servers"] = true;
    body = serializeBody(doc);
  }
  const Created env = createCall(pd, d, "create env", "/v1/environments", std::move(body), err);
  if (env.id.empty()) return std::string();
  ids.envId = closed ? open + "," + env.id : env.id + ids.envId.substr(comma);
  hlog::logf("anthropic: env %s", env.id.c_str());
  writeThrough(pd.setAntEnvId, pd.antEnvId, ids.envId, "env id");
  return env.id;
}

// A model name from an LLM-chosen spawn directive keys the "model=agentid;" map,
// so anything outside [A-Za-z0-9._-] (the map's '=' / ';' delimiters above all)
// falls back to the default rather than corrupting it.
static const char* safeModel(const char* model, const char* defaultModel) {
  if (!model || !*model) return defaultModel;
  for (const char* p = model; *p; ++p) {
    char ch = *p;
    if (!((ch>='A'&&ch<='Z')||(ch>='a'&&ch<='z')||(ch>='0'&&ch<='9')||ch=='-'||ch=='.'||ch=='_')) {
      hlog::logf("anthropic: unsafe model name '%s' -> default", logSafe(model, 64).c_str());
      return defaultModel;
    }
  }
  return model;
}

// Fit the connector layer's MCP attachments to managed-agents-2026-04-01. Live
// 2026-10-10 the API refused both shapes the connector layer emits: an inline
// `authorization_token` ("unknown field" - credentials ride a vault attached to
// the session) and an mcp_servers entry that no `mcp_toolset` tool references
// ("declared but no mcp_toolset in tools references them"). Either made EVERY
// spawn fail at agent creation for an owner with an Anthropic MCP connector. So
// a server that needs a token is left off (logged) instead of failing the spawn,
// and each remaining server gets its mcp_toolset with always_allow: the device
// has no tool-confirmation path, and MCP toolsets default to always_ask, which
// would park the session in requires_action forever (OpenAI's attach uses
// require_approval "never" for the same reason). Vault credentials: CUM-519.
static void fitMcpServers(JsonDocument& agent) {
  JsonArray servers = agent["mcp_servers"].as<JsonArray>();
  if (servers.isNull()) return;
  for (size_t i = servers.size(); i-- > 0;) {
    if (servers[i]["authorization_token"].isNull()) continue;
    const std::string name = servers[i]["name"] | "";
    hlog::logf("anthropic: connector %s needs a vault credential - left off the sub-agent",
               logSafe(name, 40).c_str());
    servers.remove(i);
  }
  if (!servers.size()) { agent.remove("mcp_servers"); return; }
  JsonArray tools = agent["tools"].as<JsonArray>();
  for (JsonObject srv : servers) nimbus::orch::anthropicToolset(srv, tools.add<JsonObject>(), /*helper=*/true);
}

// Lane E2-CON1: an agent holds what it was made from, so a connector added, changed or removed since never reached a helper.
// Its set-up is compared by a hash at every dispatch, and the agent updated in place when it differs, or once after a restart
// (the hash is not stored; an update that changes nothing makes no new version). A session that runs keeps the version it
// started with. `made`: the agent was just created from `body`.
// `own` (review D10: a helper never runs with a connector the owner has removed): when the update did not land, the lists this one
// session gets of its own, as the end of a JSON object. No answer, a 429 or a 5xx say nothing of the lists: those of now. Another
// refusal may be theirs: the built-in tools alone. The next helper tries the update again.
static void agentUpToDate(const ProviderDeps& pd, const Directive& d, const std::string& id, std::string body, AntIds& ids,
                          std::string* own) {
  const std::hash<std::string> hash;
  const size_t whose = hash(id), now = whose ^ hash(body);
  size_t& known = ids.setUps[whose % 8];   // two agents on one slot: an update more than needed, never one less
  if (known != now && own) {
    if (body.find("\"mcp_servers\"") == std::string::npos) body.replace(body.size() - 1, 1, ",\"mcp_servers\":[]}");   // left out: kept
    FabricErr err;
    const int code = createCall(pd, d, {"update agent", kAntUpdateMs}, ("/v1/agents/" + id).c_str(), body, err).code;
    if (!is2xx(code)) {
      if (code <= 0 || code == 429 || code >= 500) *own = body.substr(body.find(",\"tools\":"));
      else *own = ",\"tools\":[{\"type\":\"agent_toolset_20260401\"}],\"mcp_servers\":[]}";
      return;
    }
    hlog::logf("anthropic: agent %s updated", id.c_str());
  }
  known = now;
}

// Anthropic pins the model on the AGENT (no per-session model field), so each
// model needs its own agent: the cached id for `model`, created on first use.
// The owner's connectors ride the agent too, so a sub-agent started for anyone else
// (connector_grant.h: built-ins only) never reuses the owner's agent: it gets one
// of its own, keyed "<model>~b" (a model name never holds '~'), and so does one that works in an app of his
// (worksInApp), "<model>~a": the one without a mark carries no app. "" + `err` on failure. `own`: the session's own
// lists, when it needs them (agentUpToDate).
static std::string agentFor(const ProviderDeps& pd, const Directive& d, const char* defaultModel,
                            AntIds& ids, FabricErr& err, std::string& own) {
  const char* model = safeModel(d.model, defaultModel);
  const bool builtins = nimbus::orch::currentConnectorGrant() == nimbus::orch::ConnectorGrant::BuiltinsOnly;
  const bool app = worksInApp(pd, d);
  const std::string key = std::string(model) + (builtins ? "~b" : app ? "~a" : "");
  std::string cached = agentInMap(ids.agentMap, key);
  if (!cached.empty() && (!kAntNewWait || pd.routerBase)) return cached;   // over the router no connector rides an agent
  std::string body;
  {
    JsonDocument doc;
    doc["name"]   = std::string("Nimbus Agent (") + model + ")";
    doc["model"]  = model;
    doc["system"] = "You are an autonomous assistant agent running on a managed "
                    "sandbox. Use your tools (bash, web search/fetch, files) to "
                    "complete the task fully, then give the final result concisely.";
    JsonArray tools = doc["tools"].to<JsonArray>();
    tools.add<JsonObject>()["type"] = ANT_TOOLSET;
    // Owner-configured connectors ride the managed agent as mcp_servers[] - the
    // session created against this agent inherits them (sub-agents only; the head
    // is one forced tool) - fitted to the managed-agents shape (fitMcpServers).
    if (pd.attachAnthropic && (app || !kAntNewWait)) { pd.attachAnthropic(doc); fitMcpServers(doc); }
    body = serializeBody(doc);
  }
  const bool made = cached.empty();
  if (made) {
    cached = createCall(pd, d, "create agent", "/v1/agents", kAntNewWait ? body : std::move(body), err).id;
    if (cached.empty()) return cached;
    ids.agentMap += key + "=" + cached + ";";
    hlog::logf("anthropic: agent %s for %s", cached.c_str(), key.c_str());
    writeThrough(pd.setAntAgentMap, pd.antAgentMap, ids.agentMap, "agent map");
  }
  if (kAntNewWait) agentUpToDate(pd, d, cached, std::move(body), ids, made ? nullptr : &own);
  return cached;
}

constexpr int kFileMissing = -9999;   // no transport's code: a file is not in the request, nothing was sent

// Send a user.message turn to an existing session, with the files of a start (null: none). Returns the HTTP status or
// kFileMissing; `doc` keeps the error envelope for the caller's log.
static int sendTurn(const ProviderDeps& pd, const char* sessionId, const char* text,
                    JsonDocument& doc, const Directive* files = nullptr) {
  std::string body;
  {
    JsonDocument d;
    JsonArray evs = d["events"].to<JsonArray>();
    JsonObject ev = evs.add<JsonObject>();
    ev["type"] = "user.message";
    helperparts::putParts(ev["content"].to<JsonArray>(), files ? *files : Directive{},
                          text ? std::string(text) : std::string(), helperparts::Wire::Anthropic);
    body = serializeBody(d);
  }
  BodySplices splices;
  if (files && !helperparts::splice(body, *files, splices)) return kFileMissing;
  JsonDocument filter; keepErrorEnvelope(filter);   // the success body is not read
  std::string path = std::string("/v1/sessions/") + sessionId + "/events";
  return antRequest(pd, "POST", path, std::move(body), doc, filter, kHeadRoundCeilingMs, kBetaManagedAgents, &splices);
}

// The session request, built from the ids THIS dispatch resolved (never re-read
// from the cache it just wrote - the CUM-481 bug).
static std::string sessionBody(const std::string& agentId, const std::string& envId, const std::string& own) {
  std::string b = own.empty() ? "{\"agent\":\"" : "{\"agent\":{\"type\":\"agent_with_overrides\",\"id\":\"";   // the bare id = its latest version
  b += agentId;
  b += '"';
  b += own;   // this session's own lists, to the object's end
  b += ",\"environment_id\":\"";
  b += envId;
  b += "\"}";
  return b;
}

// Lane QW4 (CUM-776): the turn that starts the run got no answer. When it went out, the
// run may have started with no job id to poll or stop it, so the session is interrupted
// now (a cancel always goes out; a confirmed one reads the session back and counts what
// it used). The dispatch's own transport verdict is returned.
// Round 3 (merge review blocker 1): when that interrupt is not confirmed either (it
// failed, or the session has not stopped yet), the session id is never dropped: the job
// engine takes it (takeUnseenRun) and keeps stopping and counting it in the background.
static FabricErr turnUnanswered(const ProviderDeps& pd, const std::string& sessionId, uint32_t sentAtMs) {
  const bool unseen = wire::lastExchange().noResponse || wire::lastExchange().partial;
  const FabricErr e = wire::subTransportErr(pd, sentAtMs, kSyncSubCeilingMs);
  if (!unseen) return e;
  const std::string job = std::string("anthropic:") + sessionId;
  const FabricErr stop = antCancel(pd, job.c_str());
  if (stop != FabricErr::Ok && stop != FabricErr::NotFound) noteUnseenRun(job);
  return e;
}

enum class SetUp : uint8_t { Good, Gone, Unread };
// Is this resource archived? It is read-only for good then and starts no session. Unread: nobody can say (no answer, a refusal,
// an answer without the field).
static SetUp archived(const ProviderDeps& pd, const std::string& path) {
  JsonDocument filter, doc;
  filter["archived_at"] = true;
  const int code = antRequest(pd, "GET", path, std::string(), doc, filter, kAntUpdateMs);
  const JsonObjectConst read = doc.as<JsonObjectConst>();
  if (!is2xx(code) || read.begin() == read.end()) return SetUp::Unread;
  return doc["archived_at"].isNull() ? SetUp::Good : SetUp::Gone;
}

// Lane E2-SML5: is the session refused because its agent or environment is gone? A 404 says so; behind a 400 it is one reason
// of many (an account without credit is another), so the two are read (free of charge).
static SetUp setUpNow(const ProviderDeps& pd, const Created& session, const std::string& agentId, const std::string& envId) {
  if (session.deadRef) return SetUp::Gone;
  if (!kAntNewWait || session.code != 400) return SetUp::Good;
  const SetUp agent = archived(pd, "/v1/agents/" + agentId);
  return agent == SetUp::Good ? archived(pd, "/v1/environments/" + envId) : agent;
}

// The environment, the agent and a session of theirs, which runs nothing yet. "" + `err` on failure. A set-up that cannot be read
// is dropped for the next dispatch, once in a boot: a start that fails for good is worse than one set-up too many.
static std::string sessionFor(const ProviderDeps& pd, const Directive& d, const char* defaultModel, FabricErr& err) {
  AntIds& ids = antIds(pd);
  // A cached set-up that is gone is made anew here, once; the earlier engine does so at the next dispatch.
  for (int tries = kAntNewWait && !(ids.envId + ids.agentMap).empty() ? 2 : 1;; --tries) {
    const std::string envId = envFor(pd, d, ids, err);
    if (envId.empty()) return envId;
    std::string own;
    const std::string agentId = agentFor(pd, d, defaultModel, ids, err, own);   // per-model agent (cached)
    if (agentId.empty()) return agentId;

    const Created session = createCall(pd, d, "create session", "/v1/sessions", sessionBody(agentId, envId, own), err);
    if (!session.id.empty()) return session.id;
    const SetUp now = setUpNow(pd, session, agentId, envId);
    if (now == SetUp::Good || (now == SetUp::Unread && ids.droppedUnread)) return session.id;
    // The cached env/agent are gone or archived provider-side - forget them (RAM and NVS).
    ids.envId.clear();
    ids.agentMap.clear();
    writeThrough(pd.setAntEnvId, pd.antEnvId, "", "env id reset");
    writeThrough(pd.setAntAgentMap, pd.antAgentMap, "", "agent map reset");
    ids.droppedUnread |= now == SetUp::Unread;
    if (tries == 1 || now == SetUp::Unread) return session.id;
  }
}

std::string antModelRun(const char* defaultModel, const Directive& d) { return safeModel(d.model, defaultModel); }

FabricErr antDispatch(const ProviderDeps& pd, const char* defaultModel,
                      const Directive& d, char outJobId[72]) {
  if (!pd.key || pd.key("anthropic").empty()) { hlog::log("anthropic: no API key"); return FabricErr::Auth; }
  FabricErr err = FabricErr::RemoteFail;
  const std::string session = sessionFor(pd, d, defaultModel, err);
  if (session.empty()) return err;
  // The job id must carry the session id WHOLE ("anthropic:<id>" in 72 bytes),
  // or polls and cancel would address a different session than the turn runs.
  if (session.size() > 72 - sizeof("anthropic:")) {
    hlog::logf("anthropic: create session: id too long (%u chars)", (unsigned)session.size());
    return FabricErr::RemoteFail;
  }

  // The run starts with this turn (the environment, agent and session above run
  // nothing by themselves, so a cut there is "did not start"): a turn cut after it
  // went out may have started the paid run.
  JsonDocument turnDoc;
  const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
  // OA-107: a file task is told where the device collects files from (antPoll
  // lists the session's /mnt/session/outputs/ files and the device downloads them).
  std::string task = d.instruction ? d.instruction : "";
  if (nimbus::orch::isFileSkill(d.skill ? d.skill : "") && !d.files) task += kAntOutputsHint;
  helperparts::hintBeforeTexts(task, d, kAntOutputsHint);   // engine 2: every task (lane E2-SUB1)
  const int code = sendTurn(pd, session.c_str(), task.c_str(), turnDoc, &d);
  if (code == kFileMissing) return FabricErr::BadRequest;
  if (code <= 0) {
    logCallFail("send turn", code, turnDoc);
    return turnUnanswered(pd, session, t0);
  }
  if (!is2xx(code)) return chainErr(d, "send turn", code, turnDoc);

  snprintf(outJobId, 72, "anthropic:%s", session.c_str());
  hlog::logf("anthropic: session %s started", session.c_str());
  return FabricErr::Ok;
}

// What one session.status_idle means for the job, per the documented rule
// (stop polling on any stop_reason except requires_action): end_turn is done;
// requires_action is the session waiting on a client event (not reachable with
// this agent's always-allow toolsets, so it stays Running rather than ending a
// live job); anything else - retries_exhausted, budget_reached, or a reason this
// code does not know yet - ends the job as an error instead of Running forever
// (a Running job has no give-up timer in the job engine).
static void applyIdle(const char* stopReason, bool& done, bool& errored, ResultEnvelope& env) {
  if (!strcmp(stopReason, "end_turn")) { done = true; return; }
  if (!stopReason[0] || !strcmp(stopReason, "requires_action")) return;
  errored = true;
  if (!strcmp(stopReason, "retries_exhausted"))
    strncpy(env.error, "the agent stopped after repeated errors", sizeof(env.error) - 1);
  else
    snprintf(env.error, sizeof(env.error), "the agent stopped early (%s)",
             logSafe(stopReason, 40).c_str());
}

// Text length of one agent.message event (its text blocks summed).
static size_t antMessageLen(JsonObjectConst ev) {
  size_t n = 0;
  for (JsonObjectConst c : ev["content"].as<JsonArrayConst>())
    if (!strcmp(c["type"] | "", "text")) n += strlen(c["text"] | "");
  return n;
}

// Append one agent.message's text blocks to the reply. Messages after the first
// are separated by a blank line. The writer cuts on a character boundary with a
// visible marker when the 16 KB envelope is full (a raw byte cut split characters)
// and keeps every later block for the spill (L19-36), so all of them are fed.
static void antAppendMessage(JsonObjectConst ev, wire::ReplyWriter& w) {
  if (w.used && antMessageLen(ev)) w.append("\n\n", 2);
  for (JsonObjectConst c : ev["content"].as<JsonArrayConst>()) {
    if (strcmp(c["type"] | "", "text") != 0) continue;
    const char* t = c["text"] | "";
    w.append(t, strlen(t));
  }
}

// CUM-514: the artifact a sub-agent's run produced, without its narration.
// Managed Agents buffers each model request's text into ONE agent.message event,
// so the agent's working narration ("I'll start with Boverket's own pages...",
// said before a tool call) arrives as separate, short messages ahead of the
// report - and used to be glued onto the saved artifact with no separator. The
// rule: the artifact is the LONGEST message (a tie goes to the later one) plus
// every message after it (a closing note after the report is kept). A message
// BEFORE it is narration - and dropped - only if it is short (under a quarter of
// the longest, never under kAntNarrationMin, never over kAntNarrationMax); a long
// earlier message is part of the
// work (a report written over several requests) and is kept, in order. A
// one-message run is unchanged. Bounded by the envelope (a longer artifact goes to
// the overflow record whole, L19-36).
static const size_t kAntNarrationMin = 240;
static const size_t kAntNarrationMax = 600;
// The bytes of each message, 0 for one that is left out: a short working note. `at`: the longest one's place.
static std::vector<uint32_t> antSizes(JsonArrayConst messages, size_t& at) {
  std::vector<uint32_t> size(messages.size());
  size_t i = 0;
  for (JsonObjectConst m : messages) {
    size[i] = (uint32_t)antMessageLen(m);
    if (size[i] >= size[at]) at = i;
    ++i;
  }
  if (!size.empty()) {
    const size_t narration = std::min(std::max<size_t>(size[at] / 4, kAntNarrationMin), kAntNarrationMax);
    for (i = 0; i < at; ++i)
      if (size[i] < narration) size[i] = 0;
  }
  return size;
}
// When they are more than a reply and its file hold, the earliest are left out too, never the longest. Answers the bytes of these.
static size_t antGivesWay(std::vector<uint32_t>& size, size_t at) {
  size_t total = 0, gone = 0;
  for (const uint32_t n : size) total += n ? n + 2 : 0;   // with the blank line between two
  for (size_t i = 0; i < at && total + (gone ? 64 : 0) > kReplyOverflowMax + 2; ++i) {   // 64: the line that says so
    if (!size[i]) continue;
    total -= size[i] + 2;
    gone += size[i];
    size[i] = 0;
  }
  return gone;
}
// Answers where the report begins in the whole reply: at the first message that is at least half as long as the longest, or, when
// that one lies too far before it for a report turn to reach the longest, at the longest itself.
static uint32_t antArtifactText(JsonArrayConst messages, char* out, size_t cap, const std::string& tailNote) {
  size_t at = 0, i = 0, begins = 0;
  std::vector<uint32_t> size = antSizes(messages, at);
  wire::ReplyWriter w(out, cap);
  const size_t gone = kAntNewWait ? antGivesWay(size, at) : 0;
  char lost[64] = "";   // the first line of the reply, which its file has, and the first of its notes, which a report turn reads
  if (gone) w.append(lost + 1, (size_t)snprintf(lost, sizeof(lost), "\n[%u bytes of its earliest messages were not kept]", (unsigned)gone) - 1);
  bool begun = false;
  for (JsonObjectConst m : messages) {
    const size_t n = size[i];
    const bool longest = i++ == at;
    if (!n) continue;
    const size_t here = w.whole + (w.used ? 2 : 0);
    if ((!begun && n * 2 >= size[at]) || (longest && here - begins > 3000)) begins = here, begun = true;
    antAppendMessage(m, w);
  }
  if (gone || !tailNote.empty()) w.appendTail(lost + tailNote);   // the one channel for what it reports
  return (uint32_t)begins;
}

// The sandbox path that begins at `at`, "" for the outputs folder alone. Printable ASCII only
// (agent text may carry control bytes or invisible characters): the path rides a log line and
// the owner's reply.
static std::string antPathAt(const char* at) {
  const size_t dir = strlen(kAntOutputsDir);
  size_t n = dir;
  while ((unsigned char)at[n] > 0x20 && (unsigned char)at[n] < 0x7f && !strchr("`'\")]>,;", at[n]) && n < 160) n++;
  while (n > dir && strchr(".:", at[n - 1])) n--;   // a sentence's own full stop
  return n > dir ? std::string(at, n) : std::string();
}

// What the run's messages say about its files, in one pass, and whether the device has them.
struct AntNamed {
  bool folder = false;    // a message names the outputs folder
  std::string last;       // L19-37: the sandbox path the last message that names one gives for its
                          // deliverable. The managed agent writes a long report to its sandbox and then
                          // summarises; on 19 Oct the device synthesised from the 6 KB summary while the
                          // report stayed in the sandbox.
  std::string missing;    // review J2: the first path whose file is not among the captured ones. A path ends
                          // at a space or a letter outside ASCII: a captured name that begins like it counts
};
static bool antCaptured(const ResultEnvelope& env, const std::string& path) {
  const char* name = path.c_str() + path.rfind('/') + 1;   // "" (the folder, or no path) is no file
  const size_t n = std::min(strlen(name), sizeof(env.artifacts[0].label) - 1);
  bool got = !n;
  for (int i = 0; i < env.artifactCount; ++i) got = got || !strncmp(env.artifacts[i].label, name, n);
  return got;
}
static AntNamed antNamed(JsonArrayConst messages, const ResultEnvelope& env) {
  AntNamed out;
  for (JsonObjectConst ev : messages) {
    bool here = false;
    for (JsonObjectConst c : ev["content"].as<JsonArrayConst>()) {
      const char* const text = c["text"] | "";
      const char* const first = strstr(text, kAntOutputsDir);
      for (const char* at = first; at; at = strstr(at + 1, kAntOutputsDir)) {
        const std::string path = antPathAt(at);
        if (at == first && !path.empty()) out.last = path;
        if (out.missing.empty() && !antCaptured(env, path)) out.missing = path;
      }
      here = here || first;
    }
    out.folder = here || (out.folder && kAntNewWait);
  }
  return out;
}

// Provenance from the session's own event list: every agent.tool_use,
// agent.mcp_tool_use and agent.custom_tool_use event is a tool the sub ran; a
// web_search or web_fetch use is a web run. True when `ev` was one.
static bool antCountTool(const char* type, JsonObjectConst ev, ResultEnvelope& env, nimbus::orch::ToolTally& byName) {
  if (strcmp(type, "agent.tool_use") && strcmp(type, "agent.mcp_tool_use") && strcmp(type, "agent.custom_tool_use"))
    return false;
  if (env.toolRuns < 0xFFFF) env.toolRuns++;
  const char* nm = ev["name"] | "";
  byName.ran(nm);   // CUM-824: the same events by name
  if ((!strcmp(nm, "web_search") || !strcmp(nm, "web_fetch")) && env.webRuns < 0xFFFF) env.webRuns++;
  return true;
}

// ---- session output files (OA-107, L19-37) ----------------------------------
// A managed-agent sub builds a file (a PDF, a chart, a CSV) in its sandbox and
// saves it under /mnt/session/outputs/; the Files API keeps every such file,
// scoped to the session (GET /v1/files?scope_id=<session>, verified live
// 2026-10-22 on claude-haiku-5-5: a 1,550 B PDF listed and downloaded). When the
// session is done, antPoll lists them into artifacts[] and the device's
// "anthropic" capture backend (provider_file_fetch) streams each one to the file
// store. The listing lags the idle event by a second or two (measured: empty on
// the first call, listed 2 s later), so a done session stays Running while a file of
// it may still be on its way (antFilesMayStillCome).

// The session's output files into env.artifacts[] (the capture cap, then an
// honest note for any past it, added to `tail`: the reply's one tail channel). Returns the files listed, kAntListFailed when the
// listing could not be read (a poll later tries again), or kAntListSkipped for a
// session that ran on the router (its files belong to the router account and are
// never this device's to fetch).
static const int kAntListFailed = -1;
static const int kAntListSkipped = -2;
static int antListOutputs(const ProviderDeps& pd, const char* sid, ResultEnvelope& env, std::string& tail) {
  if (pd.routerBase && !pd.routerBase().empty()) return kAntListSkipped;
  JsonDocument filter;
  JsonObject fi = filter["data"].add<JsonObject>();
  fi["id"] = true;
  fi["filename"] = true;
  fi["downloadable"] = true;
  keepErrorEnvelope(filter);
  JsonDocument doc;
  const int code = antRequest(pd, "GET", std::string("/v1/files?scope_id=") + sid, "", doc,
                              filter, kHeadRoundCeilingMs, kBetaSessionFiles);
  if (code != 200) {
    if (code > 0) logCallFail("list output files", code, doc);
    return kAntListFailed;
  }
  int listed = 0, dropped = 0;
  for (JsonObjectConst f : doc["data"].as<JsonArrayConst>()) {
    const char* id = f["id"] | "";
    if (!id[0] || !(f["downloadable"] | true)) continue;
    listed++;
    if (env.artifactCount >= nimbus::orch::kMaxArtifacts) { dropped++; continue; }
    nimbus::orch::Artifact& a = env.artifacts[env.artifactCount++];
    strncpy(a.type, "file", sizeof(a.type) - 1);
    strncpy(a.url, id, sizeof(a.url) - 1);
    strncpy(a.label, f["filename"] | "", sizeof(a.label) - 1);
  }
  if (dropped > 0)
    tail += "\n[note: the run produced " + std::to_string(dropped) + " more file(s) beyond the " +
            std::to_string(nimbus::orch::kMaxArtifacts) + "-file capture limit - they were NOT captured]";
  hlog::logf("anthropic: session %s output files %d", sid, listed);
  return listed;
}

// What is known of a done session whose files may still be on their way to the listing, keyed
// by session (RAM, a few places: sub-agents are polled one at a time on one task).
struct AntOutputWait { char sid[64]; uint32_t sinceMs; uint8_t polls, behind; int16_t listed; };
static AntOutputWait s_antWait[4];
// The session's place: the one it has, else a free one, else the one whose wait began longest
// ago (a stopped run may leave its place taken).
static AntOutputWait& antOutputWait(const char* sid, uint32_t nowMs) {
  AntOutputWait* slot = &s_antWait[0];
  for (AntOutputWait& w : s_antWait) {
    if (!strncmp(w.sid, sid, sizeof(w.sid) - 1)) return w;
    if (slot->sid[0] && (!w.sid[0] || (int32_t)(w.sinceMs - slot->sinceMs) < 0)) slot = &w;
  }
  *slot = AntOutputWait{};
  strncpy(slot->sid, sid, sizeof(slot->sid) - 1);
  slot->sinceMs = nowMs;
  slot->listed = kAntListSkipped;   // no look yet
  return *slot;
}
// The session has ended; may a file of it still be on its way to the listing? Files are
// listed one by one, so it is over when two looks in a row list the same number. With none
// listed, a session whose messages name the folder, or whose listing could not be read, waits
// as long as that can take. One that names nothing but ran a tool that can write a file (any
// but the search and the page fetch) waits a few seconds: nobody would hear of its file
// otherwise. A run that only searched or wrote is over at once. `nowMs` 0: this host has no
// clock, and only the first polls count.
static bool antFilesMayStillCome(bool named, const ResultEnvelope& env, int listed, const char* sid, uint32_t nowMs) {
  if (listed == kAntListSkipped || (listed > 0 && !kAntNewWait)) return false;
  const bool unnamed = listed == 0 && !named;
  if (unnamed && (!kAntNewWait || env.toolRuns <= env.webRuns)) return false;
  AntOutputWait& w = antOutputWait(sid, nowMs);
  if (listed > 0 && w.listed == listed) return false;
  w.listed = (int16_t)listed;
  if (w.polls < 0xFF) ++w.polls;
  if (w.polls <= (unnamed ? 0 : kAntOutputPolls)) return true;
  return nowMs && nowMs - w.sinceMs < (unnamed ? kAntUnnamedWaitMs : kAntOutputWaitMs);
}
// What a finished run made and the device did not get, in the reply's tail.
static void antSayWhatIsMissing(const AntNamed& named, const ResultEnvelope& env, int listed, const char* sid,
                                bool couldWrite, std::string& tail) {
  if (env.artifactCount) {   // some came: a named one that did not (past the capture cap it is said already)
    if (kAntNewWait && listed <= env.artifactCount && !named.missing.empty())
      tail += "\n[file left in the sandbox, not retrieved: " + named.missing + "]";
  } else if (!named.last.empty()) {   // L19-37: so its summary is never taken as the report
    tail += "\n[report left in the sandbox, not retrieved: " + named.last +
            " - this reply is the agent's summary, not the report]";
    hlog::logf("anthropic: %s left its report in the sandbox (%s), not retrieved", sid, named.last.c_str());
  } else if (kAntNewWait && listed == kAntListFailed) {
    tail += "\n[its files could not be listed]";
  } else if (kAntNewWait && couldWrite) {   // lane E2-SUB1: a file saved in another folder was lost without a word
    tail += plain::texts::tool_results::kNoFileBack;
  }
}
// The job is over, its usage read too: its place is free again (a later run starts from zero).
static void antOutputWaitDone(const char* sid) {
  for (AntOutputWait& w : s_antWait)
    if (!strncmp(w.sid, sid, sizeof(w.sid) - 1)) w = AntOutputWait{};
}

// Lane DEF: a finished session's billed usage (GET /v1/sessions/<id>). The events poll
// carries none, so without this read an Anthropic sub-agent's spend never reached the
// monthly spend ceiling, the Usage page or the budgets. One GET per finished job (a
// GET passes the paid-call gate). A cut or busy (429) read answers Network, so the job
// is polled again and the read retried; any other failure delivers the result and
// counts the session's estimate (fail-closed, never zero), so a read that keeps failing
// never costs the owner the result.
static FabricErr antSessionUsage(const ProviderDeps& pd, const char* sid, ResultEnvelope& env) {
  JsonDocument filter;
  filter["usage"] = true;
  keepErrorEnvelope(filter);
  JsonDocument doc;
  const int code = antRequest(pd, "GET", std::string("/v1/sessions/") + sid, "", doc, filter);
  if (code <= 0 || code == 429) {
    if (code > 0) logCallFail("session usage", code, doc);
    return FabricErr::Network;
  }
  // Billed per search, beside the tokens. The session's own count when it is larger: a run that was not read whole.
  const JsonVariantConst ran = doc["usage"]["server_tool_use"];
  const uint32_t counted = (ran["web_search_requests"] | 0u) + (ran["web_fetch_requests"] | 0u);
  nimbus::orch::meterSubSearchRuns("anthropic", std::max<uint32_t>(env.webRuns, kAntNewWait ? counted : 0));
  if (code != 200) {
    logCallFail("session usage", code, doc);
    env.promptTokens = nimbus::orch::kSessionInputEstimateTokens;
    env.completionTokens = (uint32_t)((strlen(env.reply) + 1) / 2);
    return FabricErr::Ok;
  }
  const nimbus::orch::TokenUsage u =
      nimbus::orch::anthropicSessionUsage(doc["usage"].as<ArduinoJson::JsonVariantConst>());
  env.promptTokens = u.promptTokens;
  env.completionTokens = u.completionTokens;
  env.cacheReadTokens = u.cacheReadTokens;
  env.cacheWriteTokens = u.cacheWriteTokens;
  return FabricErr::Ok;
}

static FabricErr antPollErr(int code, const JsonDocument& doc) {
  if (code == 200)                return FabricErr::Ok;
  if (code == 404)                return FabricErr::NotFound;   // session gone/expired
  if (code == 401 || code == 403) return FabricErr::Auth;
  if (code <= 0)                  return FabricErr::Network;     // transient
  logCallFail("poll", code, doc);
  return FabricErr::RemoteFail;
}

// Whether this event ends a run. An idle does by its reason (applyIdle). A session.error says itself what comes next: after
// "retrying" the session works on, without the connector or the picture that failed; anything else (exhausted, terminal, or a
// word this code does not know) is an end (review H3 of lane E2-EVP1). The earlier engine takes each error for one.
static bool antEnds(JsonObjectConst ev) {
  const char* type = ev["type"] | "";
  if (!strcmp(type, "session.error")) return !kAntNewWait || strcmp(ev["error"]["retry_status"]["type"] | "", "retrying") != 0;
  if (strcmp(type, "session.status_idle") != 0) return !strcmp(type, "session.status_terminated");
  const char* why = ev["stop_reason"]["type"] | "";
  return why[0] && strcmp(why, "requires_action") != 0;
}

// What a look has read of a run. Its documents are in the deps' allocator (the device's PSRAM): a short message in the default
// one is a small block, and those go to internal memory first (review H2 of lane E2-EVP1).
struct AntRun {
  JsonDocument doc;   // {"data": the messages in their order}. Never parsed into: a document that was parsed into and then added
                      // to misses the library's own limit of 65,535 slots, and writes over itself (review H1)
  bool done = false, errored = false, terminated = false, ended = false;
  bool couldWrite = false;   // it ran a tool that can write a file
  bool byError = false;   // it ended by errors, and `error`, the newest one's text, is why
  std::string error;
  std::string kinds;   // the types of its errors, each one once
  bool whole = true;   // no page is left, and its messages fit a document
  nimbus::orch::ToolTally byName;
  std::string tail;   // notes that must reach the head whole (the reply's tail channel)
  explicit AntRun(const ProviderDeps& pd) : doc(makeDoc(pd)) {}
  JsonArrayConst messages() const { return doc["data"].as<JsonArrayConst>(); }
  bool said() const {   // it wrote something: a message can be empty
    for (JsonObjectConst m : messages())
      if (antMessageLen(m)) return true;
    return false;
  }
};

// Lane E2-SUB1: a tool that can leave a file behind.
static bool antWrites(const char* type, const char* tool) {
  return !strcmp(type, "agent.tool_use") && (!strcmp(tool, "bash") || !strcmp(tool, "write") || !strcmp(tool, "edit"));
}

// One event of a run: an end, a tool (counted at once), or a message, which is kept.
static void antTake(AntRun& r, JsonObjectConst ev, ResultEnvelope& env) {
  const char* type = ev["type"] | "";
  r.ended = r.ended || antEnds(ev);
  if (!strcmp(type, "agent.message")) {
    JsonObject m = r.doc["data"].add<JsonObject>();
    m["type"] = "agent.message";
    JsonArray blocks = m["content"].to<JsonArray>();
    for (JsonObjectConst c : ev["content"].as<JsonArrayConst>()) {
      if (strcmp(c["type"] | "", "text") != 0) continue;
      JsonObject block = blocks.add<JsonObject>();
      block["type"] = "text";
      block["text"] = c["text"].as<const char*>();
    }
  } else if (!strcmp(type, "session.status_idle")) {
    const char* why = ev["stop_reason"]["type"] | "";
    applyIdle(why, r.done, r.errored, env);
    r.byError = r.byError || !strcmp(why, "retries_exhausted");
  } else if (!strcmp(type, "session.error")) {
    r.error = ev["error"]["message"] | "agent error";
    if (antEnds(ev)) r.errored = r.byError = true;
    const char* const kind = ev["error"]["type"] | "unknown";
    if (kAntNewWait && r.kinds.find(kind) == std::string::npos) {   // one log line for each
      r.kinds += kind;
      hlog::logf("anthropic: %s", logSafe(kind + (": " + r.error), 200).c_str());
    }
    if (!kAntNewWait) strncpy(env.error, r.error.c_str(), sizeof(env.error) - 1);   // the last word wins there
  } else if (!strcmp(type, "session.status_terminated")) {
    r.terminated = true;
  } else if (antCountTool(type, ev, env, r.byName)) {
    r.couldWrite |= antWrites(type, ev["name"] | "");
  }
}

// A finished run that had an error: what its result says of it. Never the provider's words: they can tell of the owner's account,
// and the result can be another person's (docs/harness.md). The log has them.
static void antSayError(AntRun& r) {
  if (r.kinds.find("mcp_") != std::string::npos)   // mcp_connection_failed_error, mcp_authentication_failed_error
    r.tail += "\n[note: a tool server could not be used during this run (no connection, or its login was refused)]";
  else if (!r.said())
    r.tail += "\n[note: its provider had an error during this run]";
}

// What the ends that were read come to: a failed run and its reason, or a finished one. The words of an error count when the run
// ended by errors, or with nothing said and no tool used: a session that could not even begin ends its turn as well, and "(done)"
// would hide it. One that worked and said nothing is done, and its result says that there was an error.
static void antSettle(AntRun& r, ResultEnvelope& env) {
  if (r.terminated && !r.done && !r.errored) {   // over for good, with no other word of its end (review J5)
    r.errored = r.byError = true;
    strncpy(env.error, "the agent was ended by its provider", sizeof(env.error) - 1);
  }
  if (r.done && !r.errored && !r.error.empty() && !r.said() && !env.toolRuns) r.errored = r.byError = true;
  if (kAntNewWait && r.byError && !r.error.empty()) strncpy(env.error, r.error.c_str(), sizeof(env.error) - 1);
  if (r.done && !r.errored && !r.error.empty()) antSayError(r);
}

// One question about a run's events, answered into `page`.
static FabricErr antAsk(const ProviderDeps& pd, const std::string& path, const JsonDocument& filter, JsonDocument& page) {
  return antPollErr(antRequest(pd, "GET", path, "", page, filter), page);
}

// Whether a kept message says what these blocks say.
static bool antSame(JsonArrayConst kept, JsonArrayConst blocks) {
  size_t i = 0;
  for (JsonObjectConst c : blocks) {
    if (strcmp(c["type"] | "", "text") != 0) continue;
    if (strcmp(kept[i++]["text"] | "", c["text"] | "") != 0) return false;
  }
  return i == kept.size();
}

// The newest messages of a run whose middle is not read (review H5): the report is the last thing an agent writes. A document
// that is full, or gets full by them, begins anew with them. One that is there already is not taken twice.
static FabricErr antNewestMessages(const ProviderDeps& pd, const std::string& events, const JsonDocument& filter,
                                   JsonDocument& page, AntRun& r, ResultEnvelope& env) {
  if (r.doc.overflowed()) r.doc.clear();
  const FabricErr err = antAsk(pd, events + "?order=desc&limit=10&types[]=agent.message", filter, page);
  if (err != FabricErr::Ok) return err;
  const JsonArrayConst newest = page["data"].as<JsonArrayConst>();
  for (int round = 0; round < 2; ++round) {
    for (size_t i = newest.size(); i-- > 0;) {
      bool have = false;
      for (JsonObjectConst m : r.messages()) have = have || antSame(m["content"], newest[i]["content"]);
      if (!have) antTake(r, newest[i], env);
    }
    if (!r.doc.overflowed()) break;
    r.doc.clear();
  }
  r.tail += "\n[note: this run was too long to read whole - some of its earlier messages are missing here]";
  return FabricErr::Ok;
}

// Whether a list that should have the run's end may only be behind the answer that named it (review H7): a few looks, no more.
static bool antListIsBehind(const char* sid, uint32_t nowMs) {
  AntOutputWait& w = antOutputWait(sid, nowMs);
  return w.behind < kAntOutputPolls && ++w.behind;
}

// The run's events, page after page in their order.
static FabricErr antReadPages(const ProviderDeps& pd, const std::string& path, const JsonDocument& filter, JsonDocument& page,
                              AntRun& r, ResultEnvelope& env) {
  std::string next;
  for (int read = 0; read < kAntEventPages; ++read) {
    const FabricErr err = antAsk(pd, read ? path + "&page=" + nimbus::orch::mcp::oauth::pctEncode(next) : path, filter, page);
    if (err != FabricErr::Ok) return err;
    for (JsonObjectConst ev : page["data"].as<JsonArrayConst>()) antTake(r, ev, env);
    next = page["next_page"] | "";
    if (next.empty() || r.doc.overflowed()) break;
  }
  r.whole = next.empty() && !r.doc.overflowed();
  return FabricErr::Ok;
}

// Lane E2-EVP1: a look at a run asks for its ends alone, the newest first (177 B of a real one), and reads its events only when
// there is one. The whole list grew to 113 KB in three minutes of a busy run, and a device looks every 1.5 to 15 s. The events
// come in pages, 1,000 on one at most, oldest first, and are read as if they had come in one answer. A run that goes on leaves
// `r` empty. The earlier engine reads the first page at every look, as released.
static FabricErr antReadRun(const ProviderDeps& pd, const char* sid, uint32_t nowMs, AntRun& r, ResultEnvelope& env) {
  // Only the event type, message text, idle stop_reason, tool name, error message and what follows it (plus a refused poll's
  // error envelope).
  JsonDocument filter, page = makeDoc(pd), ends = makeDoc(pd);
  deserializeJson(filter, R"({"data":[{"type":1,"content":[{"type":1,"text":1}],"stop_reason":{"type":1},"name":1,)"
                          R"("error":{"type":1,"message":1,"retry_status":{"type":1}}}],"next_page":1})");
  keepErrorEnvelope(filter);
  const std::string events = std::string("/v1/sessions/") + sid + "/events";
  const std::string path = events + "?types[]=agent.message&types[]=session.status_idle&types[]=session.error"
                           "&types[]=agent.tool_use&types[]=agent.mcp_tool_use&types[]=agent.custom_tool_use" +
                           (kAntNewWait ? "&types[]=session.status_terminated&limit=1000" : "");
  if (!kAntNewWait) return antReadPages(pd, path, filter, page, r, env);
  FabricErr err = antAsk(pd, events + "?order=desc&limit=10&types[]=session.status_idle&types[]=session.error"
                         "&types[]=session.status_terminated", filter, ends);
  JsonObjectConst end;   // the newest one; none, and the run goes on
  for (JsonObjectConst ev : ends["data"].as<JsonArrayConst>())
    if (end.isNull() && antEnds(ev)) end = ev;
  if (err != FabricErr::Ok || end.isNull()) return err;
  err = antReadPages(pd, path, filter, page, r, env);
  if (err == FabricErr::Ok && !r.whole) err = antNewestMessages(pd, events, filter, page, r, env);
  if (err != FabricErr::Ok || r.ended) return err;
  if (!r.whole || !antListIsBehind(sid, nowMs)) antTake(r, end, env);
  return err;
}

FabricErr antPoll(const ProviderDeps& pd, const char* jobId, ResultEnvelope& env) {
  const char* colon = strchr(jobId, ':');
  if (!colon) return FabricErr::BadRequest;
  const char* sid = colon + 1;
  strncpy(env.jobId,   jobId,       sizeof(env.jobId)   - 1);
  strncpy(env.backend, "anthropic", sizeof(env.backend) - 1);
  env.toolRuns = env.webRuns = 0;
  const uint32_t now = pd.nowMs ? pd.nowMs() : 0;

  AntRun run(pd);
  const FabricErr got = antReadRun(pd, sid, now, run, env);
  if (got != FabricErr::Ok) return got;
  run.byName.copyTo(env.toolNames);
  antSettle(run, env);
  const bool errored = run.errored;
  bool done = run.done;
  // OA-107 / L19-37 capture: a finished run lists its output files into artifacts[]
  // first, and is polled again while one may still come.
  if (done && !errored) {
    const int listed = antListOutputs(pd, sid, env, run.tail);
    const AntNamed named = antNamed(run.messages(), env);
    done = !antFilesMayStillCome(named.folder, env, listed, sid, now);
    if (done) antSayWhatIsMissing(named, env, listed, sid, run.couldWrite, run.tail);
  }
  env.reportAt = antArtifactText(run.messages(), env.reply, sizeof(env.reply), run.tail);

  if (errored)    env.state = JobState::Error;
  else if (done)  { env.state = JobState::Done; if (!env.reply[0]) strncpy(env.reply, "(done)", sizeof(env.reply)-1); }
  else            env.state = JobState::Running;
  if (!errored && !done) return FabricErr::Ok;
  const FabricErr read = antSessionUsage(pd, sid, env);
  if (read == FabricErr::Ok) antOutputWaitDone(sid);   // cut: the next look goes on from here, with no new wait
  return read;
}

FabricErr antAnswer(const ProviderDeps& pd, const char* jobId, const char* userText) {
  const char* colon = strchr(jobId, ':');
  if (!colon) return FabricErr::BadRequest;
  JsonDocument doc;
  int code = sendTurn(pd, colon + 1, userText, doc);
  if (is2xx(code)) return FabricErr::Ok;
  logCallFail("answer", code, doc);
  return FabricErr::RemoteFail;
}

FabricErr antCancel(const ProviderDeps& pd, const char* jobId) {
  const char* colon = strchr(jobId, ':');
  if (!colon) return FabricErr::BadRequest;
  // Interrupt the in-flight run (DELETE alone won't halt a running session).
  std::string body = "{\"events\":[{\"type\":\"user.interrupt\"}]}";
  JsonDocument filter; keepErrorEnvelope(filter);
  JsonDocument doc;
  std::string path = std::string("/v1/sessions/") + (colon + 1) + "/events";
  int code = antRequest(pd, "POST", path, std::move(body), doc, filter);
  // Round 3: accepted, but the session has not stopped yet (or its read failed): not
  // confirmed, so the job engine keeps it and counts it when it settles.
  if (is2xx(code) && wire::lastExchange().cancelUnsettled) return FabricErr::RemoteFail;
  if (!is2xx(code)) logCallFail("cancel", code, doc);
  // Lane QW4: a session the provider no longer has (404, 410) has nothing left running.
  if (!is2xx(code) && code != 404 && code != 410) return FabricErr::RemoteFail;
  antOutputWaitDone(colon + 1);   // nobody asks for its files any more
  return is2xx(code) ? FabricErr::Ok : FabricErr::NotFound;
}

// Recursively drop "description" keys from a schema node. Anthropic's strict
// tool-use compiles the schema into a grammar with a hard size budget, and the
// single-source field descriptions push ours past it ("compiled grammar is too
// large"). Descriptions are semantically inert for ENFORCEMENT - and the model
// still reads them via ORCH_FIELD_DOCS in the system prompt (generated from
// the same macros), so nothing is lost and the source stays single.
static void stripDescriptions(ArduinoJson::JsonVariant v) {
  if (v.is<ArduinoJson::JsonObject>()) {
    ArduinoJson::JsonObject o = v.as<ArduinoJson::JsonObject>();
    o.remove("description");
    for (ArduinoJson::JsonPair kv : o) stripDescriptions(kv.value());
  } else if (v.is<ArduinoJson::JsonArray>()) {
    for (ArduinoJson::JsonVariant e : v.as<ArduinoJson::JsonArray>()) stripDescriptions(e);
  }
}

// R3 (row 23): the schema is ADVISORY here (no strict:true), so the top-level
// required list can be lean - only reply. The device parser treats every other
// field as optional, and a lean list stops the head re-emitting unchanged
// fields as empty values: a logging turn spent 3,000 output tokens on
// 1,240 B of content (sdlog m00000622). The strict wires (OpenAI, Mistral,
// custom) keep the full list: their validators demand it.
static void leanOrchRequired(ArduinoJson::JsonVariant schema) {
  schema["required"].to<ArduinoJson::JsonArray>().add("reply");
}

// ---- multi-turn tool-use loop (ReAct) ---------------------------------------
// The head model calls registry tools (memory.*/session.*/web.search) mid-turn,
// sees each result, and iterates, terminating when it emits the orch_turn tool.
// Anthropic Messages is STATELESS, so we replay a growing messages[] each round -
// routed to the deps allocator (device: PSRAM) so it doesn't eat internal SRAM.
// The portable runHeadLoop owns all the bounds (rounds/deadline/heap/bytes) +
// fail-soft; this closure is just "build request -> send -> parse -> accumulate"
// per round.
// Render the Anthropic messages[] array from the CANONICAL transcript (Context
// Fabric Stage 2 phase 2). The transcript is the device-owned record the
// controller fills (user seed + per-round prose/calls/results); each round's
// request body is re-rendered from it, replacing the old private msgs[]
// accumulator. Wire rules preserved exactly:
//   - the seeded user turn is msgs[0], string content;
//   - an assistant message appears ONLY for rounds that carried tool_use (the
//     prefill rule - a stalled text-only round is never echoed, because a
//     trailing assistant message + forced tool_choice 400s);
//   - every tool_use is answered by a tool_result in the following user message
//     (the API validates the pairing);
//   - tool_result content is clipped UTF-8-safe under ArduinoJson's 65535-byte
//     string ceiling (a longer string stores as NULL and 400s the request).
//   - an image.look result that shows an earlier photo again carries it as
//     [text, image] when this host sees images, else a caption's answer (R1).
static void renderAntMessages(const nimbus::orch::Transcript& tr, ArduinoJson::JsonArray msgs,
                              bool showingImages, bool sees,
                              const std::map<std::string, std::string>* thinkingByCall = nullptr) {
  namespace orch = nimbus::orch;
  using Kind = orch::TranscriptItem::Kind;
  const auto& e = tr.entries();
  imageparts::LookRender looks(tr, sees, imageparts::Dialect::Anthropic);
  // The seeded user turn (pinned; always first). A request that does not show the
  // turn's photos reads their machine transcriptions in place of their labels (R1).
  for (const auto& it : e) {
    if (it.kind != Kind::User) continue;
    JsonObject u = msgs.add<JsonObject>();
    u["role"] = "user";
    wire::putFieldStr(u["content"], imageparts::userText(tr, it.text, showingImages), "the user message");
    break;
  }
  // Walk rounds in order. Entries are appended in round order by construction.
  int round = -1;
  size_t i = 0;
  while (i < e.size()) {
    if (e[i].kind == Kind::User) { i++; continue; }
    round = e[i].round;
    // Collect this round's prose / calls / results.
    std::string prose;
    std::vector<size_t> calls, results;
    for (; i < e.size() && e[i].kind != Kind::User && e[i].round == round; i++) {
      switch (e[i].kind) {
        case Kind::AssistantText:
          if (!prose.empty()) prose += "\n";
          prose += e[i].text;
          break;
        case Kind::ToolUse:    calls.push_back(i);   break;
        case Kind::ToolResult: results.push_back(i); break;
        default: break;
      }
    }
    if (calls.empty()) continue;   // prefill rule: prose-only rounds are not echoed
    JsonObject a = msgs.add<JsonObject>();
    a["role"] = "assistant";
    JsonArray ac = a["content"].to<JsonArray>();
    // R3 (preserved thinking): a round's thinking blocks replay UNCHANGED
    // before the calls they preceded - Anthropic enforces this on accounts
    // created on or after 31 Aug 2026, and the signature is validated, so the
    // bytes are stored verbatim at read time and never re-cut.
    if (thinkingByCall) {
      const auto it = thinkingByCall->find(e[calls.front()].id);
      if (it != thinkingByCall->end() && !it->second.empty()) {
        JsonDocument tb;
        if (deserializeJson(tb, it->second) == DeserializationError::Ok &&
            tb.is<ArduinoJson::JsonArrayConst>())
          for (ArduinoJson::JsonObjectConst blk : tb.as<ArduinoJson::JsonArrayConst>())
            ac.add(blk);   // deep-copy within this doc's allocator
      }
    }
    if (!prose.empty()) {
      JsonObject t = ac.add<JsonObject>();
      t["type"] = "text";
      wire::putModelStr(t["text"], prose, "replayed prose");
    }
    for (size_t ci : calls) {
      JsonObject tu = ac.add<JsonObject>();
      tu["type"] = "tool_use";
      tu["id"]   = e[ci].id;
      tu["name"] = e[ci].name;
      JsonDocument args;
      if (deserializeJson(args, e[ci].text) == DeserializationError::Ok)
        tu["input"] = args;
      else
        tu["input"].to<JsonObject>();
    }
    if (!results.empty()) {
      JsonObject u = msgs.add<JsonObject>();
      u["role"] = "user";
      JsonArray uc = u["content"].to<JsonArray>();
      for (size_t ri : results) {
        JsonObject trr = uc.add<JsonObject>();
        trr["type"]        = "tool_result";
        trr["tool_use_id"] = e[ri].id;
        std::string lookWords;
        size_t j = 0;
        switch (looks.render(e[ri], lookWords, j)) {
          case imageparts::LookRender::Show::Attach: looks.putResult(trr, lookWords, j); break;
          case imageparts::LookRender::Show::Text:
            wire::putModelStr(trr["content"], lookWords, e[ri].name.c_str());
            break;
          case imageparts::LookRender::Show::NotALook:
            wire::putModelStr(trr["content"], e[ri].text, e[ri].name.c_str());
            break;
        }
        if (e[ri].isError) trr["is_error"] = true;
      }
    }
  }
}

// The stalled round, answered: a prose-only (stalled) round is never echoed on
// tool rounds (prefill rule), but on the forced final round after a stall the
// prose IS the answer the owner is waiting for. It rides back as an assistant
// message followed by a user nudge (so the request still ends on a user turn), and
// the final round keeps that answer instead of writing a different one (18 Oct: a
// 305 estimate thrown away for a 345 one written blind).
static void antEchoStall(const nimbus::orch::Transcript& tr, JsonArray msgs) {
  using Kind = nimbus::orch::TranscriptItem::Kind;
  int last = -1;
  bool calls = false;
  std::string prose;
  for (const auto& it : tr.entries()) {
    if (it.kind == Kind::User) continue;
    if (it.round > last) { last = it.round; calls = false; prose.clear(); }
    if (it.kind == Kind::ToolUse) calls = true;
    if (it.kind == Kind::AssistantText && !it.text.empty()) prose += (prose.empty() ? "" : "\n") + it.text;
  }
  if (calls || prose.empty()) return;
  JsonObject a = msgs.add<JsonObject>();
  a["role"] = "assistant";
  JsonObject t = a["content"].add<JsonObject>();
  t["type"] = "text";
  wire::putModelStr(t["text"], prose, "the stalled answer");
  JsonObject u = msgs.add<JsonObject>();
  u["role"] = "user";
  u["content"] = "Now call orch_turn with your final complete turn, keeping the answer you gave above.";
}

// One loop request body: the rendered conversation, the per-round system text,
// the tools (orch_turn always; the registry specs on tool rounds), tool_choice
// auto on EVERY round (never forced: Sonnet 5.5, Opus 5.5 and Fable 5.1 answer a
// forced tool_choice with HTTP 400 - verified live 18 Oct), and the output cap and
// effort for this attempt.
struct AntLoopReq {
  const std::string* model;
  const layout::PromptParts* parts;   // the turn's prompt, split once (prompt_layout.h)
  const std::string* capReason;
  const HeadTools* ht;
  bool allowTools;
  uint32_t maxTokens;
  const char* effort;
  int* reattached = nullptr;   // lane IMG: re-attach kept photos to the history (direct key); the count
  size_t textBudget = kWireBodyMax;   // the request's own budget, less a photo round's share
};
// noinline (lane STACK): built before the request and done before it is sent, so its
// documents never sit in the round's frame under the response parse on tg_poll.
__attribute__((noinline))
static bool antLoopBody(const ProviderDeps& pd, const AntLoopReq& a, JsonArray msgs,
                        std::string& body, std::string& err) {
  JsonDocument req = makeDoc(pd);
  req["model"]      = *a.model;
  req["max_tokens"] = a.maxTokens;
  if (a.effort && *a.effort) req["output_config"]["effort"] = a.effort;
  // R3 (prompt_layout.h): system = the static and shelf blocks, each with a
  // cache point (the TTL from the parts); the history rides as real messages
  // before the turn's own, its last message carrying the third point; the
  // moving fourth point sits on the last message (cacheLastMessage). That is
  // the documented maximum of 4 - a later point already covers the tools
  // prefix, so the old point on the last tool is gone. The per-turn block (the
  // notice included) leads the seeded user message (applied in the render
  // step, so a retry never doubles it), so a forced final round still hits
  // every cached block.
  {
    layout::PromptParts round = *a.parts;
    if (!round.split)
      round.stat = wire::roundInstructions(round.stat, *a.capReason);   // the legacy single string
    layout::putAnthropicSystem(req["system"].to<JsonArray>(), round);
    JsonArray out = req["messages"].to<JsonArray>();
    layout::putAnthropicHistory(out, round);
    // Lane IMG: a recent photo kept at the provider rides its own history message as a
    // file reference (the same bytes every turn, so the cached prefix holds).
    if (a.reattached) *a.reattached = imageparts::reattachHistory(out, out.size());
    for (JsonObject m : msgs) out.add(m);
    layout::cacheLastMessage(out);
  }
  JsonArray toolsArr = req["tools"].to<JsonArray>();
  JsonObject ot = toolsArr.add<JsonObject>();
  ot["name"]        = "orch_turn";
  ot["description"] = "Return your COMPLETE orchestrator turn. This is your FINAL "
                      "answer and ENDS the turn - call it once you have everything. "
                      "Only reply is required: OMIT every field you are not using "
                      "this turn rather than sending it empty or unchanged.";
  JsonDocument sd = makeDoc(pd);
  if (deserializeJson(sd, nimbus::orch::ORCH_SCHEMA_BODY, DeserializationOption::NestingLimit(16))) {
    err = "schema parse";
    return false;
  }
  stripDescriptions(sd.as<ArduinoJson::JsonVariant>());
  leanOrchRequired(sd.as<ArduinoJson::JsonVariant>());   // row 23
  ot["input_schema"] = sd;
  // CUM-641: the full tool set rides EVERY round, the forced final round
  // included - a round that shrank the array to orch_turn lost the whole
  // tools segment of the cache and rewrote it at 1.25x. The final-round notice
  // (on the per-turn block) is what tells the model to finish now.
  for (size_t i = 0; i < a.ht->specs.size(); i++) {
    const auto& spec = a.ht->specs[i];
    JsonObject t = toolsArr.add<JsonObject>();
    t["name"]        = spec.name;
    t["description"] = spec.description;
    JsonDocument ssd = makeDoc(pd);
    if (deserializeJson(ssd, spec.schemaJson, DeserializationOption::NestingLimit(16)) ==
        DeserializationError::Ok)
      t["input_schema"] = ssd;
    else
      t["input_schema"].to<JsonObject>();
  }
  req["tool_choice"]["type"] = "auto";   // may call a tool OR finish (orch_turn) - every round
  // An UNSPLIT prompt (sub-agent briefs, the dream) keeps the tools-prefix
  // point: nothing else it sends is cached, and it has points to spare.
  if (!a.parts->split)
    toolsArr[toolsArr.size() - 1]["cache_control"]["type"] = "ephemeral";
  if (!wire::serializeChecked(req, body, err)) return false;
  return bodyWithinBudget(body, a.textBudget, err);   // this request's own budget (photos splice after)
}

// Read one loop response into `out`: the FIRST orch_turn's input is the turn and
// the scan goes on (calls after it are still tool calls - CUM-526); text blocks
// are collected into HeadStep.text (Glass Box A4, observed only). Returns the
// stop_reason.
__attribute__((noinline))   // read after the response: kept out of the round's frame (lane STACK)
static std::string antReadRound(const JsonDocument& resp, nimbus::orch::HeadStep& out,
                                 std::map<std::string, std::string>* thinkingByCall = nullptr) {
  std::string pendingThinking;   // this round's thinking blocks, serialized verbatim
  bool thinkingStashed = false;
  for (JsonObjectConst c : resp["content"].as<JsonArrayConst>()) {
    const char* ty = c["type"] | "";
    if (strcmp(ty, "thinking") == 0) {
      // R3: store the block's thinking text + signature EXACTLY as served -
      // the replay must be byte-unchanged and the signature is validated.
      std::string blk;
      serializeJson(c, blk);
      if (pendingThinking.empty()) pendingThinking = "[";
      else pendingThinking += ",";
      pendingThinking += blk;
      continue;
    }
    if (strcmp(ty, "text") == 0) {
      const char* txt = c["text"] | "";
      if (txt[0]) {
        if (!out.text.empty()) out.text += "\n";
        out.text += txt;
      }
      continue;
    }
    if (strcmp(ty, "tool_use") != 0) continue;
    const char* nm = c["name"] | "";
    std::string args; serializeJson(c["input"], args);
    if (!strcmp(nm, "orch_turn")) {
      if (!out.finished) { out.finished = true; out.finalTurn = args; }
      continue;
    }
    nimbus::orch::HeadToolCall call;
    call.id       = c["id"] | "";
    call.name     = nm;
    call.argsJson = (args.length() && args != "null") ? args : "{}";
    out.toolCalls.push_back(call);
    // The thinking blocks that preceded this round's FIRST call ride under
    // its id (the renderer emits them before the calls, unchanged).
    if (thinkingByCall && !thinkingStashed && !pendingThinking.empty()) {
      thinkingStashed = true;
      (*thinkingByCall)[call.id] = pendingThinking + "]";
    }
  }
  return resp["stop_reason"] | "";
}

// STEP FACTORY (Stage 2 phase 5): one Anthropic model turn against the shared
// canonical transcript. ⚠ Lifetime contract: `ht`, `usage` and `tr` are captured
// BY REFERENCE - the caller's frame must outlive every call of the returned step
// (true for runAntLoop and for the engine's fabric loop, both of which hold them
// across runHeadLoop). `pd` and the split `instructions` are copied.
nimbus::orch::HeadStepFn antLoopStep(const ProviderDeps& pd,
                                     const std::string& instructions,
                                     const HeadTools& ht,
                                     nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr) {
  namespace orch = nimbus::orch;
  const std::string model = pd.orchModel ? pd.orchModel("anthropic") : std::string();
  // Replay budget - the replayed tool results a round keeps: the derived replay of the
  // round's own budget, never under v5.1.1's 16 KB. That figure was the DEVICE's
  // contiguous-heap ceiling for the TLS send (Board 1, 2026-08-05: a 65,672 B body
  // failed at intLargest~19 K while bodies <=52 KB sent fine); bodies now go out in
  // paced 4 KB slices from PSRAM. The tool results ride the transcript under it
  // (Transcript::trimToolOutputs, append-only).
  constexpr size_t kReplayFloorBytes = 16384;
  // The static, summary and dynamic parts, split once per turn (prompt_layout.h)
  // from the prompt repaired to valid UTF-8 (wire.h: the system prompt is
  // repaired, never clipped; serializeChecked still guards every body).
  std::string sys;
  wire::putFieldStr(sys, instructions, "the system prompt");
  const layout::PromptParts parts = layout::split(sys);
  // R3: this turn's thinking payloads, keyed by the round's first tool-call id. They ride the
  // transcript: a refit rebuilds this step on a shortened prompt, and the replay still needs them.
  auto* thinkingByCall = &tr.signedThinking();

  return [&ht, usage, &tr, pd, model, parts, thinkingByCall](
             bool allowTools,
             const std::vector<orch::HeadToolResult>& prior,
             uint32_t budgetMs,
             const std::string& capReason) -> orch::HeadStep {
    namespace orch = nimbus::orch;
    (void)prior;   // the transcript already carries every result (recorded by the
                   // controller after dispatch, before this step runs)
    orch::HeadStep out;
    wire::lastExchange() = wire::LastExchange{};   // a step refused before the wire inherits nothing
    const bool routed = wire::routedDeps(pd);
    const uint32_t roundMs = wire::clampRoundMs(budgetMs, wire::headCeilingMs(routed, kHeadRoundCeilingMs));
    // This round's own budget (the host and model that send it).
    const std::unique_ptr<const wire::RoundBudget> rbBox = wire::newRoundBudget(pd, "anthropic", model, routed);
    const wire::RoundBudget& rb = *rbBox;
    const size_t replay = wire::replayBytesFor(rb, kReplayFloorBytes);
    const RoundKind kind = allowTools ? RoundKind::ToolRound : RoundKind::FinalRound;
    OutputCap cap = tableCap("anthropic", model, kind);   // the table's, until the load is known

    // 1) render messages[] from the canonical transcript (fresh doc per round -
    //    no cross-round accumulator to leak or drift). Append-only replay
    //    (prompt_layout.h): every message already sent keeps its bytes, so each
    //    round reads the previous round's request from the cache. The newest
    //    results are clipped to the room left under the replay budget instead of
    //    folding older rounds (which rewrote them every round).
    if (tr.toolBytes() > replay) tr.trimToolOutputs(replay);
    // R1: the photos ride the seeded user message when this model takes images and
    // no provider refused them this turn; uploaded once (the Files API) where the key
    // is direct, so the later rounds reference them instead of re-sending them.
    orch::TurnImages* imgs = imageparts::shown(tr, "anthropic", model);
    if (imgs && !imgs->uploadTried) {
      imgs->uploadTried = true;
      if (imgs->uploadOnce) imageparts::antUploadImages(pd, *imgs);
    }
    // R1: a photo image.look showed again rides its tool result when this host sees.
    bool sees = imageparts::sees(tr, "anthropic", model);
    // Kept photo files are this key's: a router head never references them; and this
    // chat's: an upload is kept for, and re-attached in, the chat it came from.
    const bool direct = !pd.routerBase || pd.routerBase().empty();
    imageparts::setLoopChat(parts.cache.key, pd.nowMs ? pd.nowMs() : 0);
    JsonDocument conv = makeDoc(pd);
    JsonArray msgs;
    std::string seedErr;   // the seed over flatPromptBudget()
    auto render = [&]() {
      msgs = conv.to<JsonArray>();
      if (direct && sees) imageparts::useFileRefs(*tr.images());
      renderAntMessages(tr, msgs, imgs != nullptr, sees, thinkingByCall);
      // R3: the per-turn block (the final-round notice included) LEADS the
      // seeded user message, so the system blocks and the history stay
      // byte-stable across rounds and turns. Once per render: the messages
      // array is rebuilt above, so a re-render never doubles the prefix.
      seedErr.clear();
      if (parts.split && msgs.size() > 0 && !strcmp(msgs[0]["role"] | "", "user")) {
        layout::PromptParts led = parts;
        led.dyn = wire::roundInstructions(led.dyn, capReason);
        const std::string seed = layout::userWithDynamic(led, msgs[0]["content"] | "");
        // A head turn's seed over flatPromptBudget(): refused with its own wording below.
        wire::seedWithinBudget(seed, seedErr);
        wire::putFieldStr(msgs[0]["content"], seed, "the user message");
      }
      if (!allowTools && capReason == "stalled") antEchoStall(tr, msgs);
      if (msgs.size() > 0 && !strcmp(msgs[msgs.size() - 1]["role"] | "", "assistant")) {
        // A trailing assistant message is a prefill, which current models reject.
        // The renderer always answers tool_use rounds with their results, so this
        // shouldn't trigger - but if it ever does, the request stays valid.
        JsonObject u = msgs.add<JsonObject>();
        u["role"] = "user";
        u["content"] = "Now call orch_turn with your final complete turn.";
      }
      // 1b) every string content as one text block, so a message has the same bytes
      //     whether or not it is the last one (the one antLoopBody gives the moving
      //     cache point).
      layout::textAsBlocks(msgs);
      // 1c) the photos before the turn text in the seeded message (never a cache
      //     point: the moving one stays on the last text block, after them).
      if (imgs && msgs.size() > 0) imageparts::putParts(msgs[0], *imgs, imageparts::Dialect::Anthropic);
    };
    render();
    // A string dropped while the conversation was rendered (conv is its own
    // document, copied into req as a null) is refused before the send.
    if (conv.overflowed()) {
      out.ok = false;
      out.kind = orch::StepErr::BadRequest;
      out.error = "request field over 64 KB (dropped while the request was built)";
      hlog::logf("wire: %s", out.error.c_str());
      return out;
    }

    JsonDocument filter;
    JsonObject ci = filter["content"].add<JsonObject>();
    ci["type"] = true; ci["id"] = true; ci["name"] = true; ci["input"] = true; ci["text"] = true;
    ci["thinking"] = true; ci["signature"] = true;   // R3: preserved-thinking replay (verbatim)
    filter["stop_reason"] = true;
    filter["stop_details"]["category"] = true;   // a refusal names its category
    filter["error"]["message"] = true;
    filter["error"]["type"] = true;
    filter["usage"]["input_tokens"]  = true;   // per-round token usage (summed below)
    filter["usage"]["output_tokens"] = true;
    filter["usage"]["cache_read_input_tokens"]     = true;   // prompt-cache hits
    filter["usage"]["cache_creation_input_tokens"] = true;   // prompt-cache writes
    filter["model"] = true;   // served model echo -> fallback disclosure (CUM-236)

    // 2) one request, and at most one retry after a cut with a body that differs
    //    (more room, one effort step down) - never the identical body.
    for (int attempt = 0; attempt < 2; ++attempt) {
      out = orch::HeadStep();
      int reattached = 0;
      // The photos' window cost comes off the text budget (a file reference costs the same
      // tokens as inline bytes; only the inline ones add upload time).
      const uint32_t photoTok = imageparts::photoTokens(tr.images(), imgs != nullptr, sees,
                                                        imageparts::Dialect::Anthropic);
      AntLoopReq a{&model, &parts, &capReason, &ht, allowTools, attempt ? cap.retryTokens : cap.maxTokens,
                   attempt ? cap.retryEffort : cap.effort, direct && sees ? &reattached : nullptr,
                   imageparts::photoTextBudget(rb.budget, photoTok)};
      std::string body;
      BodySplices splices;
      auto build = [&] {
        body.clear();
        splices.clear();
        if (!seedErr.empty()) {
          out.error = seedErr;
          return false;
        }
        return antLoopBody(pd, a, msgs, body, out.error) &&
               imageparts::spliceAll(body, sees ? tr.images() : nullptr, imgs != nullptr, splices, out.error);
      };
      bool built = build();
      if (built && attempt == 0) {
        // The load is known: a photo round that cannot carry a final answer inside the
        // window is refused (the loop gives up older history, then reads the photos as
        // text), and the cap that fits the load replaces the table's.
        built = wire::fitRoundToLoad(wire::RoundFitIn{rb, kind, roundMs, photoTok, a.textBudget, true}, body,
                                     splices, cap, out.error);
        a.maxTokens = cap.maxTokens;
      }
      if (!built) {
        out.ok = false;
        out.kind = orch::StepErr::BadRequest;
        return out;
      }
      const uint32_t maxTokens = a.maxTokens;
      const size_t textBytes = body.size();
      // 3) send - the body is serialized ONCE into a contiguous buffer and handed
      //    to the transport whole (single TLS write); the photos are spliced in at
      //    send time.
      JsonDocument resp = makeDoc(pd);
      const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
      const bool fileRefs = imageparts::bodyHasFileRef(body);
      if (reattached > 0)
        hlog::logf("anthropic: %d recent photo(s) ride their history message (kept files)", reattached);
      const int code = antRequest(pd, "POST", "/v1/messages", std::move(body), resp, filter, roundMs,
                                  fileRefs ? kBetaHeadWithFiles : kBetaManagedAgents,
                                  splices.empty() ? nullptr : &splices);
      if (code <= 0) { wire::transportFailure(pd, t0, roundMs, out); return out; }
      if (code != 200 && fileRefs && imageparts::fileRefCount() > 0 &&
          imageparts::refusedFileRefs(code, resp["error"]["message"] | "")) {
        // A kept photo file is gone (a changed key, a file deleted by hand): forget it
        // (or all of them when the refusal names none) and send this round again; each
        // refusal removes at least one kept id, so this ends.
        imageparts::forgetFileRefs(tr.images(), resp["error"]["message"] | "");
        render();
        --attempt;
        continue;
      }
      const bool carried = imgs || (sees && !tr.images()->looked.empty());   // photos rode this request
      if (code != 200 && carried && imageparts::refusedImages(code, resp["error"]["message"] | "") &&
          imageparts::rejectAndRetry(tr.images(), "orchTurn(ant-loop)", code, "anthropic")) {
        // The provider refused the photos themselves: this round again, reading their
        // transcriptions (the fallback captioner), and so does the rest of the turn.
        imgs = nullptr;
        sees = false;
        render();
        --attempt;
        continue;
      }
      imageparts::noteSent(imgs, code);   // a 2xx: the head has seen the turn's photos
      if (code != 200) {
        const std::string e = wire::httpErrLine("messages", code, resp["error"]["message"] | "");
        wire::httpFailure(out, code, e, e + " " + (const char*)(resp["error"]["type"] | ""));
        hlog::logf("orchTurn(ant-loop): %s", e.c_str());
        return out;
      }
      wire::addRoundUsage(resp["usage"].as<ArduinoJson::JsonObjectConst>(), usage, rb, textBytes, photoTok);
      orch::captureServedModel(usage, resp.as<ArduinoJson::JsonVariantConst>());
      JsonArrayConst content = resp["content"].as<JsonArrayConst>();
      if ((content.isNull() || content.size() == 0) && strcmp(resp["stop_reason"] | "", "max_tokens") != 0) {
        out.ok = false;
        out.kind = orch::StepErr::ServerError;   // an answer with nothing in it: worth one resend
        out.error = std::string("empty content (stop_reason=") +
                    (const char*)(resp["stop_reason"] | "?") + ")";
        return out;
      }
      const std::string sr = antReadRound(resp, out, thinkingByCall);
      // 4) the completeness gate: a reply cut at max_tokens - wherever it stopped,
      //    a finished orch_turn included - is never run and never delivered as
      //    complete (a half-written memory_write, a reply cut mid-sentence).
      if (sr == "max_tokens") {
        if (attempt == 0 && cap.hasRetry()) {
          hlog::logf("orchTurn(ant-loop): cut at %u tokens - one retry with %u (effort %s)",
                     (unsigned)maxTokens, (unsigned)cap.retryTokens,
                     *cap.retryEffort ? cap.retryEffort : "-");
          continue;
        }
        wire::cutFailure(out, "max_tokens", maxTokens);
        return out;
      }
      if (sr == "refusal") {
        out.ok = false;
        out.kind = orch::StepErr::Rejected;
        out.error = std::string("the model declined the request (refusal: ") +
                    (const char*)(resp["stop_details"]["category"] | "unspecified") + ")";
        hlog::logf("orchTurn(ant-loop): %s", out.error.c_str());
        return out;
      }
      if (sr == "model_context_window_exceeded") {
        out.ok = false;
        out.kind = orch::StepErr::Rejected;
        out.error = "the prompt is too long for the model's context window";
        return out;
      }
      if (out.finished || !out.toolCalls.empty() || out.text.empty()) return out;
      // Text only, ended normally. On the forced final round it IS the answer. On a tool
      // round it is the answer too when the turn says so (HeadLoopConfig::proseIsReply,
      // RB-Q4: the reference loop's rule; without it a second request only re-wrapped the
      // same answer in orch_turn on 40% of Sonnet and 49% of Haiku turns, and the owner got
      // the rewrite). Otherwise it is a stall: the controller gives the model one more
      // chance, with the stalled answer echoed back. Prose is the reply only - no device
      // action, memory write or spawn rides it (the engine reads it so).
      // Text that is only white space says nothing: still a stall on a tool round.
      const bool says = out.text.find_first_not_of(" \t\r\n") != std::string::npos;
      const bool ended = sr == "end_turn" || sr == "stop_sequence";
      if (ended && (!allowTools || (ht.cfg.proseIsReply && says))) {
        out.finished = true;
        out.prose = true;
        out.finalTurn = out.text;
        hlog::logf(allowTools ? "orchTurn(ant-loop): round answered in prose (%u B), the reply"
                              : "orchTurn(ant-loop): final round answered in prose (%u B)",
                   (unsigned)out.text.size());
      }
      return out;
    }
    return out;   // not reached: the second attempt always returns
  };
}

static bool runAntLoop(const ProviderDeps& pd, std::string& convId,
                       const std::string& instructions, const std::string& inputs,
                       std::string& outJson, std::string& err, const HeadTools& ht,
                       nimbus::orch::TokenUsage* usage) {
  const HostLoop loop{pd, ht, "orchTurn(ant-loop)", "anthropic",
                      [&](const std::string& ins, nimbus::orch::Transcript& tr) {
                        return antLoopStep(pd, ins, ht, usage, tr);
                      }};
  const bool ok = runHostLoop(loop, instructions, inputs, outJson, err);
  if (ok) convId = "messages";   // stateless marker (state lives in the turn's memory field)
  return ok;
}

// ---- single-shot head turn and the compaction fold ---------------------------
// One request, no tool loop. A head turn offers the orch_turn tool with
// tool_choice auto (NEVER forced: Sonnet 5.5, Opus 5.5 and Fable 5.1 answer a
// forced tool_choice with HTTP 400 - verified live 18 Oct) and accepts either the
// orch_turn input or a prose answer (the engine reads prose as the reply only: no
// device action, memory write or spawn rides it). The compaction fold (its
// instructions ARE ORCH_COMPACT_PROMPT) offers no tool at all: its reply IS the
// summary, so the request carries no 10 KB schema and the summary comes back as
// text. Both take max_tokens and effort from the output-cap table, and a reply cut
// at the limit is retried once with more room before it fails.
//
// STATELESS BY DESIGN: the turn contract carries all cross-turn state in the
// `memory` field + the World context re-composed each turn, so no server-side
// session is needed. convId is set to a marker so the caller's per-host
// conversation bookkeeping stays consistent.
namespace {
struct AntShot {
  const std::string* model;
  const std::string* instructions;
  const std::string* inputs;
  bool fold;
  uint32_t maxTokens;
  const char* effort;
  size_t budget;   // the request's own body budget
};

__attribute__((noinline))   // done before the send: kept out of orchTurnAnthropic's frame (lane STACK)
bool antShotBody(const AntShot& a, std::string& body, std::string& err) {
  JsonDocument d;
  d["model"] = *a.model;
  d["max_tokens"] = a.maxTokens;
  if (a.effort && *a.effort) d["output_config"]["effort"] = a.effort;
  // Prompt caching (prompt_layout.h) - the loop path's shape: the static and
  // shelf system blocks carry points, the history rides as real messages with
  // the third on its last item, and the moving fourth point sits on the user
  // message. A single-shot turn caches the static blocks for the NEXT turn of
  // the chat; the compaction prompt is unsplit: one system point, one on its
  // only message, one on the tool.
  const layout::PromptParts parts = [&] {
    std::string sys;
    wire::putFieldStr(sys, *a.instructions, "the system prompt");
    return layout::split(sys);
  }();
  layout::putAnthropicSystem(d["system"].to<JsonArray>(), parts);
  {
    JsonArray msgs = d["messages"].to<JsonArray>();
    layout::putAnthropicHistory(msgs, parts);
    JsonObject m = msgs.add<JsonObject>();
    m["role"] = "user";
    wire::putFieldStr(m["content"], layout::userWithDynamic(parts, *a.inputs), "the user message");
    layout::textAsBlocks(msgs);
    layout::cacheLastMessage(msgs);
  }
  if (!a.fold) {
    JsonObject tool = d["tools"].add<JsonObject>();
    tool["name"] = "orch_turn";
    tool["description"] = "Return your complete orchestrator turn. Only reply is "
                          "required: OMIT every field you are not using this turn "
                          "rather than sending it empty or unchanged.";
    // NO strict:true - VERIFIED LIVE (2026-07-06): Anthropic's strict tool-use
    // compiles the schema to a grammar with a hard size budget, and this contract
    // exceeds it even with descriptions stripped ("compiled grammar is too
    // large"). So the schema is ADVISORY; real enforcement is the device
    // validator + tolerant parser.
    JsonDocument sd;   // canonical schema (single source)
    if (deserializeJson(sd, nimbus::orch::ORCH_SCHEMA_BODY,
                        DeserializationOption::NestingLimit(16))) {   // schema depth > the default 10
      err = "schema parse";
      return false;
    }
    stripDescriptions(sd.as<ArduinoJson::JsonVariant>());   // fit the grammar budget
    leanOrchRequired(sd.as<ArduinoJson::JsonVariant>());    // row 23: reply only
    tool["input_schema"] = sd;
    d["tool_choice"]["type"] = "auto";   // never forced (see above)
    if (!parts.split)
      tool["cache_control"]["type"] = "ephemeral";   // an unsplit prompt: the tools prefix segment
  }
  if (!wire::serializeChecked(d, body, err)) return false;
  return bodyWithinBudget(body, a.budget, err);   // this request's own budget
}

// What one single-shot reply holds: the orch_turn input (the turn), else the
// prose answer, and whether it was cut at max_tokens.
struct AntShotReply {
  std::string turn;
  bool cut = false;
  std::string stop;
};
__attribute__((noinline))   // read after the response (lane STACK)
AntShotReply antReadShot(const JsonDocument& doc) {
  AntShotReply r;
  r.stop = doc["stop_reason"] | "";
  r.cut = r.stop == "max_tokens";
  std::string prose;
  for (JsonObjectConst c : doc["content"].as<JsonArrayConst>()) {
    const char* ty = c["type"] | "";
    if (!strcmp(ty, "text")) {
      const char* t = c["text"] | "";
      if (*t) prose += (prose.empty() ? "" : "\n") + std::string(t);
    } else if (!strcmp(ty, "tool_use") && !strcmp(c["name"] | "", "orch_turn") && r.turn.empty()) {
      serializeJson(c["input"], r.turn);   // the tool input IS the turn
    }
  }
  // A complete prose answer is the reply (the engine reads it as prose only).
  if (r.turn.empty() && !r.cut && (r.stop == "end_turn" || r.stop == "stop_sequence")) r.turn = prose;
  return r;
}
}  // namespace

bool orchTurnAnthropic(const ProviderDeps& pd, std::string& convId,
                       const std::string& instructions, const std::string& inputs,
                       std::string& outJson, std::string& err,
                       const HeadTools* tools, nimbus::orch::TokenUsage* usage) {
  outJson.clear(); err.clear();
  if (!pd.key || pd.key("anthropic").empty()) { err = "no Anthropic key"; return false; }

  // Multi-turn tool-use loop (opt-in): the model calls registry tools mid-turn and
  // iterates, terminating on the orch_turn tool. Falls through to the single shot
  // below when the knob is off or no tools were supplied.
  if (tools && tools->dispatch && pd.toolLoopOn && pd.toolLoopOn())
    return runAntLoop(pd, convId, instructions, inputs, outJson, err, *tools, usage);

  const std::string model = pd.orchModel ? pd.orchModel("anthropic") : std::string();
  const bool fold = instructions == nimbus::orch::ORCH_COMPACT_PROMPT;
  const RoundKind kind = fold ? RoundKind::Fold : RoundKind::SingleShot;
  // Its own budget and round (through the router at most its 90 s), and the cap that fits
  // the body's load (the table's until the load is known).
  const bool routed = wire::routedDeps(pd);
  const uint32_t roundMs = wire::headCeilingMs(routed, kHeadRoundCeilingMs);
  const std::unique_ptr<const wire::RoundBudget> rbBox = wire::newRoundBudget(pd, "anthropic", model, routed);
  const wire::RoundBudget& rb = *rbBox;
  OutputCap cap = tableCap("anthropic", model, kind);   // the table's, until the load is known
  // Keep the tool_use input UNFILTERED (it is the whole turn object); filter the
  // rest of the response envelope down to what we read.
  JsonDocument filter;
  JsonObject ci = filter["content"].add<JsonObject>();
  ci["type"] = true; ci["name"] = true; ci["input"] = true; ci["text"] = true;
  filter["stop_reason"] = true;
  filter["error"]["message"] = true;
  filter["error"]["type"] = true;
  filter["usage"]["input_tokens"]  = true;   // token usage (single-shot turn)
  filter["usage"]["output_tokens"] = true;
  filter["usage"]["cache_read_input_tokens"]     = true;   // prompt-cache hits
  filter["usage"]["cache_creation_input_tokens"] = true;   // prompt-cache writes
  filter["model"] = true;   // served model echo -> fallback disclosure (CUM-236)

  // A single shot shows no photo: the turn's photos read as their transcriptions (R1).
  const std::string seen = fold ? inputs : imageparts::blindInputs(inputs);
  for (int attempt = 0; attempt < 2; ++attempt) {
    AntShot shot{&model, &instructions, &seen, fold, attempt ? cap.retryTokens : cap.maxTokens,
                 attempt ? cap.retryEffort : cap.effort, rb.budget.wireBodyBytes};
    std::string body;
    if (!antShotBody(shot, body, err)) return false;
    if (attempt == 0) {
      BodySplices none;
      if (!wire::fitRoundToLoad(wire::RoundFitIn{rb, kind, roundMs, 0, shot.budget, true}, body, none, cap, err))
        return false;
      shot.maxTokens = cap.maxTokens;
    }
    const size_t textBytes = body.size();
    JsonDocument doc = makeDoc(pd);   // response doc -> PSRAM (retained turn content)
    const uint32_t t0 = pd.nowMs ? pd.nowMs() : 0;
    const int code = antRequest(pd, "POST", "/v1/messages", std::move(body), doc, filter, roundMs);
    if (code <= 0)   { err = wire::headTransportError(pd, t0, roundMs); return false; }
    if (code != 200) {
      err = wire::httpErrLine("messages", code, doc["error"]["message"] | "");
      hlog::logf("orchTurn(ant): %s", err.c_str());
      return false;
    }
    wire::addRoundUsage(doc["usage"].as<ArduinoJson::JsonObjectConst>(), usage, rb, textBytes, 0);
    nimbus::orch::captureServedModel(usage, doc.as<ArduinoJson::JsonVariantConst>());
    const AntShotReply r = antReadShot(doc);
    if (r.cut && attempt == 0 && cap.hasRetry()) {
      hlog::logf("orchTurn(ant): %s cut at %u tokens - one retry with %u (effort %s)",
                 fold ? "fold" : "turn", (unsigned)shot.maxTokens, (unsigned)cap.retryTokens,
                 *cap.retryEffort ? cap.retryEffort : "-");
      continue;
    }
    if (r.cut) {
      err = "cut at the output limit (" + std::to_string(shot.maxTokens) + " tokens)";
      return false;
    }
    if (r.turn.empty()) {
      // stop_reason explains the miss (a refusal, an empty reply) - surface it
      // instead of a blind "no tool_use".
      err = "no orch_turn tool_use (stop_reason=" + (r.stop.empty() ? std::string("?") : r.stop) + ")";
      return false;
    }
    outJson = r.turn;
    convId = "messages";   // stateless host: marker keeps per-host conv bookkeeping happy
    return true;
  }
  return false;   // not reached: the second attempt always returns
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// ---- web search over the Messages API (lane E2-ABL1) ------------------------------------------------------------
// A small request of its own, as OpenAI's (openai.cpp). A pause_turn counts as the end: what it wrote so far is the
// answer. The results' encrypted_content is filtered out: it is only good for sending the turn back.
namespace {
void antSearchFilter(JsonDocument& filter) {
  JsonObject block = filter["content"].add<JsonObject>();
  for (const char* k : {"type", "name", "text"}) block[k] = true;
  block["content"]["error_code"] = true;   // a failed search holds an object here, a good one a list
  JsonObject cite = block["citations"].add<JsonObject>();
  for (const char* k : {"title", "url"}) cite[k] = true;
  filter["stop_reason"] = true;
  filter["usage"] = true;
  keepErrorEnvelope(filter);
}

std::string antSearchBody(const nimbus::orch::AbilityRoute& route, const std::string& query) {
  JsonDocument req;
  req["model"] = route.model;
  req["max_tokens"] = 1024;
  req["system"] = searchInstructions();
  JsonObject msg = req["messages"].to<JsonArray>().add<JsonObject>();
  msg["role"] = "user";
  wire::putFieldStr(msg["content"], query, searchrun::kField);
  JsonObject tool = req["tools"].to<JsonArray>().add<JsonObject>();
  tool["type"] = "web_search_20250305";
  tool["name"] = "web_search";
  tool["max_uses"] = route.cap;
  return wire::serializeBody(req);
}

// What it says it is about to look up is no answer: the text after the last search is.
struct AntFound {
  std::string text;
  std::vector<websearch::Source> sources;
  uint16_t searches = 0;
};
AntFound antFound(const JsonDocument& doc) {
  AntFound f;
  for (JsonObjectConst b : doc["content"].as<JsonArrayConst>()) {
    const char* type = b["type"] | "";
    if (!strcmp(type, "server_tool_use")) f.text.clear();
    if (!strcmp(type, "web_search_tool_result")) f.searches += b["content"]["error_code"].isNull();
    if (strcmp(type, "text") != 0) continue;
    f.text += b["text"] | "";
    for (JsonObjectConst c : b["citations"].as<JsonArrayConst>()) f.sources.push_back({c["title"] | "", c["url"] | ""});
  }
  const JsonVariantConst told = doc["usage"]["server_tool_use"]["web_search_requests"];
  if (told.is<uint16_t>()) f.searches = told;
  return f;
}
}  // namespace

websearch::Result anthropicWebSearch(const ProviderDeps& pd, const nimbus::orch::AbilityRoute& route, const std::string& query) {
  websearch::Result res;
  res.hosted = true;
  std::string body = antSearchBody(route, query);
  const searchrun::Run run{pd, route, body.size(), pd.nowMs ? pd.nowMs() : 0};
  JsonDocument filter;
  antSearchFilter(filter);
  JsonDocument doc = wire::makeDoc(pd);
  const int status = antRequest(pd, "POST", "/v1/messages", std::move(body), doc, filter, searchrun::kTimeoutMs);
  if (!searchrun::answered(run, status, doc, res)) return res;
  const AntFound found = antFound(doc);
  res.searches = found.searches;
  const bool cut = !strcmp(doc["stop_reason"] | "", "max_tokens");
  searchrun::finish(run, doc, found.text, cut, found.sources, res);
  return res;
}
#endif

}  // namespace providers
}  // namespace agent
