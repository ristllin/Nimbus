#include "web_memory.h"
#include "nimbus/sd_recovery.h"   // E2-B4: the not-answering lines
#include "web_admission.h"   // big pages trickle or answer busy (internal SRAM)
#include "../sys/ps_json.h"   // PSRAM-backed JsonDocument (episodic GET)
#include "nimbus/orch/orch_schema.h"  // ORCH_D_DEVICE - the Tools tab device rows can't drift

#include <ArduinoJson.h>
#include <SD.h>                            // SD.cardType() for /api/sdprobe
#include <memory>                          // unique_ptr - heap Info[] (kMaxConnectors)
#include <new>       // std::nothrow - alloc failure degrades, never panics
#include <solide/storage.h>                // solide::storage::begin() re-probe

#include "../agent/adapters/embeddings.h"
#include "../sfx/sound_fx.h"            // ::sfx::refreshConfig() after an SD promote
#include "../sys/agent_log.h"          // agentLogTail() for GET /api/log
#include "../sys/errlog_fs.h"          // durableSkipped()/durableBytes() - /api/log meta (CUM-407/409)
#include "../agent/memory_subsystem.h"
#include "../agent/orchestrator.h"        // toolRidesLoop - /api/tools rides_loop flag (P7)
#include "../agent/connectors.h"          // provider connector catalog for /api/tools (P7)
#include "nimbus/orch/connectors_wire.h"   // connectorScope - the orchestrator-direct/subsessions-only/unavailable badge (CUM-159)
#include "../agent/skills.h"              // skill capsules surfaced in /api/tools (P7); the store is shared (G93)
#include "../agent/store.h"
#include "nimbus/store/persist.h"          // storageFullJson - embedcfg answers 507 on a full NVS (CUM-479)
#include "../sys/config_nvs.h"             // SaveScope - the scratchpad and memory-config routes answer 507
#include "webui.h"                         // webAuthOk() - /mcp token gate
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/episodic_log.h"   // civilDate + EpiQueryInfo (deep history)
#include "nimbus/orch/scratchpad.h"
#include "nimbus/orch/vector_memory.h"
#include "nimbus/orch/rbac.h"              // Role/Quota - per-namespace usage vs quota (CUM-232)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "nimbus/orch/mcp_alias.h"         // E2-Z7 G39: engine 1's tool names on the LAN /mcp endpoint
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "../agent/history_tools_device.h"   // E2-Z8: the LAN memory.search alias
#include "../agent/notes_device.h"           // E2-Z8: the LAN memory.write as a held note
#include "../agent/skills_device.h"          // E2-Z21: the LAN skill.get, the approved skill's text
#include "nimbus/orch/notes.h"
#endif
#endif

namespace nimbus::net {

namespace mem = agent::memory;
using namespace nimbus::orch;

namespace {

// POST /api/mem/import body cap: restore_device.py pages large sets under this, and a
// body past it is refused (413), never silently truncated (CUM-406).
constexpr size_t kImportMaxBody = 512u * 1024;

// POST /mcp body cap (CUM-410): one JSON-RPC 2.0 request. The largest legitimate call
// is a memory.* write whose text is already bounded by the per-entry store limits, so
// 64 KB is generous; a body past it is refused (413), never silently truncated.
constexpr size_t kMcpMaxBody = 64u * 1024;

// Body accumulator shared by /api/mem/import and /mcp, stored in the request's
// _tempObject as ONE allocation: this
// header immediately followed by the payload bytes (data()). Auth is decided on the
// first chunk before the payload buffer is sized, so an unauthenticated caller only
// ever costs this tiny header. The framework's raw free() reclaims the whole block on
// teardown (including a mid-body abort) - no owned pointer to leak.
struct ImportAcc {
  bool authed;
  bool oom;                                  // an earlier chunk failed to allocate: the
                                             // body is truncated, so onRequest answers 503
                                             // instead of dispatching a head-truncated body
  agent::memory::restore::ByteAccum bytes;   // buf = data(), hard-capped append
  char* data() { return reinterpret_cast<char*>(this) + sizeof(ImportAcc); }
};

// Shared first-chunk gate for the two JSON body endpoints (/api/mem/import and /mcp).
// Auth is decided on the FIRST chunk before any large buffer exists (unauth -> a
// header-only block, every byte dropped); the payload lives in PSRAM behind a hard cap.
//
// CUM-410: the body callback carries `index` (the running byte offset). A first-SEEN
// chunk with index != 0 means an EARLIER chunk's allocation failed and we left
// _tempObject null, so chunks were dropped and the body is already truncated: allocate a
// tiny header flagged `oom` so onRequest answers 503, and never buffer a head-truncated
// body for dispatch. Extracted into one helper so the two handlers stop being byte
// copies (keeps registerMemoryRoutes under its complexity baseline).
void accumulateJsonBody(AsyncWebServerRequest* r, const uint8_t* data, size_t len,
                        size_t index, size_t maxBody) {
  ImportAcc* acc = static_cast<ImportAcc*>(r->_tempObject);
  if (!acc) {
    const bool ok = webAuthOk(r);
    if (index != 0) {
      // A prior chunk's allocation failed: the body is truncated. Keep only a header
      // that marks the request broken; buffer nothing.
      acc = static_cast<ImportAcc*>(calloc(1, sizeof(ImportAcc)));
      r->_tempObject = acc;
      if (!acc) return;   // even the header failed: onRequest sees null -> 400/401
      acc->authed = ok;
      acc->oom = true;
      acc->bytes.init(acc->data(), 0);
      return;
    }
    const size_t cap = ok ? maxBody : 0;
    acc = static_cast<ImportAcc*>(heap_caps_calloc(1, sizeof(ImportAcc) + cap, MALLOC_CAP_SPIRAM));
    if (!acc) acc = static_cast<ImportAcc*>(calloc(1, sizeof(ImportAcc) + cap));
    r->_tempObject = acc;
    if (!acc) return;   // OOM on chunk 0: _tempObject stays null; a later chunk (index!=0)
                        // takes the branch above and marks the request broken.
    acc->authed = ok;
    acc->bytes.init(acc->data(), cap);
  }
  if (!acc->authed) return;   // refuse + drop: nothing buffered for an unauth caller
  acc->bytes.append((const char*)data, len);   // hard-capped; sets over on overflow
}

void sendJson(AsyncWebServerRequest* r, int code, const String& body) {
  AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, code, "application/json", body);
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

// Serialize `d` into a PSRAM buffer and stream it as chunked JSON, so a large
// response (an episodic page, or a vector browse page now carrying per-row
// embeddings) never spikes the AsyncTCP task's scarce internal heap. Falls back to
// a small internal String if PSRAM is exhausted. Shared by the browse + episodic
// handlers below.
void sendJsonPsram(AsyncWebServerRequest* r, JsonDocument& d) {
  size_t need = measureJson(d) + 1;
  char* raw = (char*)heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
  if (!raw) { String out; serializeJson(d, out); sendJson(r, 200, out); return; }
  size_t len = serializeJson(d, raw, need);
  std::shared_ptr<char> body(raw, free);
  AwsResponseFiller fill = net::admission::bufferFiller(body, len);
  // Internal-SRAM admission: a big page trickles, or waits (busy) while memory is short.
  if (!net::admission::admit(r, len, /*html=*/false, fill)) return;
  AsyncWebServerResponse* res = r->beginChunkedResponse("application/json", fill);
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

// Gate a memory handler on the device token (prism). Returns true (and sends 401) if
// unauthenticated. Every route here uses it - reads included, since owner-batch-2 closed
// the open-GET surface; only GET / and /logo.svg are served without a token.
static bool authBlocked(AsyncWebServerRequest* r) {
  if (webAuthOk(r)) return false;
  sendJson(r, 401, "{\"error\":\"Access token required. Scan the Sign-in QR on the device.\"}");
  return true;
}

String qparam(AsyncWebServerRequest* r, const char* name, const char* def = "") {
  if (r->hasParam(name)) return r->getParam(name)->value();
  if (r->hasParam(name, true)) return r->getParam(name, true)->value();
  return def;
}

// CUM-232 dashboard: resolve a vector namespace to an owner-facing label. A member
// chat ("chat:<id>") shows the tenant's channel label when the device still knows
// it; reserved namespaces (owner/shared/mcp) and an unlabeled/forgotten chat fall
// back to nsFriendlyLabel's plain wording. The tenant snapshot is taken once by the
// caller so a page of rows costs one lock, not one per entry.
std::string nsLabelFrom(const std::vector<nimbus::orch::Tenant>& tenants,
                        const std::string& ns) {
  if (ns.rfind("chat:", 0) == 0) {
    const std::string chatId = ns.substr(sizeof("chat:") - 1);
    for (const auto& t : tenants)
      if (t.chatId == chatId && !t.label.empty())
        return nimbus::orch::nsFriendlyLabel(ns, t.label);
  }
  return nimbus::orch::nsFriendlyLabel(ns);
}

// The role + effective quota that apply to a namespace, so the usage summary can
// show each tenant's footprint against its ceiling. Owner and shared are the
// admin's own store (unquotaed); the LAN MCP endpoint acts as a User; a member
// chat uses its tenant row's role and any per-tenant override, defaulting to the
// role's quota (0 = no limit). A forgotten chat (memories linger past removal)
// reports Unknown with the Unknown default.
void nsRoleQuota(const std::vector<nimbus::orch::Tenant>& tenants, const std::string& ns,
                 nimbus::orch::Role& roleOut, nimbus::orch::Quota& quotaOut) {
  using namespace nimbus::orch;
  if (ns == kOwnerNs || ns == kSharedNs) { roleOut = Role::Admin; quotaOut = Quota{}; return; }
  if (ns == kMcpNs) { roleOut = Role::User; quotaOut = effectiveQuota(Role::User, Quota{}); return; }
  if (ns.rfind("chat:", 0) == 0) {
    const std::string chatId = ns.substr(sizeof("chat:") - 1);
    for (const auto& t : tenants)
      if (t.chatId == chatId) {
        roleOut = t.role;
        quotaOut = effectiveQuota(t.role, t.quota);
        return;
      }
    roleOut = Role::Unknown;
    quotaOut = effectiveQuota(Role::Unknown, Quota{});
    return;
  }
  roleOut = Role::Unknown;
  quotaOut = Quota{};
}

// ---- GET /api/mem/stats ----
void handleStats(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  mem::WebLock card;   // never wait for a turn's tool on the web task (web_guard.h)
  if (!card) return net::admission::sendCardBusy(r);
  mem::Stats s = mem::stats();
  JsonDocument d;
  d["vectors"]        = s.vectorCount;
  d["scratchItems"]   = s.scratchItems;
  d["episodicMsgs"]   = s.episodicMsgs;
  d["epiTruncated"]   = s.epiHydrateTruncated;
  d["epiIndexComplete"] = s.epiIndexComplete;   // the index covers every row on the card
  d["epiBootIndexed"]   = s.epiBootIndexed;     // rows the boot scan indexed
  d["epiBackfillRows"]  = s.epiBackfillRows;    // rows indexed after boot, in the background
  d["epiFloor"]       = s.epiIndexFloorDay
                            ? nimbus::orch::AppendLogEpisodicStore::civilDate(
                                  (uint32_t)s.epiIndexFloorDay)
                            : std::string();
  d["embedAvailable"] = s.embedAvailable;
  d["embedLocked"]    = s.embedLocked;
  // Storage tier (docs/orchestrator-storage.md): where the bulk lives + the effective
  // cap, so the dashboard can show a "degraded - no SD" banner and the real ceiling.
  d["sdPresent"]      = s.sdPresent;
  // CUM-405: no card mounted this boot, but a card likely holds the owner's
  // memories. The panel raises a loud banner and reports sd=absent from this flag
  // rather than rendering the empty flash tier as if it were the real store.
  d["sdMissing"]      = s.sdMissingWithData;
  d["flashFull"]      = s.flashFull;
  d["maxVectors"]     = s.maxVectors;
  // Memory writes waiting for an embedding (an outage), and why embeddings are
  // parked ("" = not parked). They are stored once embeddings work again.
  d["pending"]        = s.pending;
  d["embedParked"]    = s.embedParked;
  d["store"]          = s.sdMissingWithData ? nimbus::sdNotAnsweringStoreLabel()   // E2-B4
                        : s.sdPresent        ? "SD /mem"
                                             : nimbus::sdFlashStoreLabel();   // ruling 193
  JsonObject e = d["embed"].to<JsonObject>();
  e["provider"] = agent::store::embedProvider();
  e["model"]    = agent::store::embedModel();
  e["dims"]     = agent::store::embedDims();
  String out; serializeJson(d, out);
  sendJson(r, 200, out);
}

// ---- GET /api/mem/vector?query=&limit= ----
void handleVectorGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  // Paginate: the store can hold thousands, so browse a page at a time (default
  // 10) and let search return only the closest handful. offset applies to browse.
  int limit = qparam(r, "limit", "10").toInt();
  if (limit <= 0 || limit > 100) limit = 10;
  int offset = qparam(r, "offset", "0").toInt();
  if (offset < 0) offset = 0;
  String query = qparam(r, "query");

  // The doc's node pool goes to PSRAM: a browse page now also carries the base64
  // embedding per row (CUM-406, so backup_device.py captures a lossless set), which
  // at limit=100 is tens of KB that must not land on the scarce internal heap. Same
  // measure-then-chunk-from-PSRAM emit as /api/mem/episodic, below.
  JsonDocument d(&agent::PsramJsonAllocator::instance());
  JsonArray arr = d["entries"].to<JsonArray>();
  // CUM-405: so an empty browse page reads as "card not detected", not "no
  // memories yet", when a card likely holds the real store (lightweight accessor,
  // no engine lock).
  d["sdMissing"] = mem::sdMissingWithData();

  // Embed the query FIRST, BEFORE taking the engine lock: embed() is a BLOCKING TLS
  // round-trip on the AsyncTCP task (~1-3 s, 20 s worst case) and must never be held
  // under mem::Lock (would stall the turn task for the whole handshake).
  std::vector<int8_t> qv;
  String err;
  if (query.length()) qv = agent::embeddings::embed(query, err);

  // Tenant labels for the per-entry namespace column (CUM-232). Snapshot BEFORE the
  // memory lock - tenantSnapshot takes its own tenant lock; keeping the two locks
  // un-nested avoids any ordering question.
  const auto tenants = query.length()
                           ? std::vector<nimbus::orch::Tenant>{}
                           : agent::orchestrator::tenantSnapshot();

  {
    mem::WebLock card;   // guard all VectorMemory access (shared with the turn task)
    if (!card) return net::admission::sendCardBusy(r);
    if (query.length()) {
      if (qv.empty()) { d["error"] = String("embed: ") + err; }
      else {
        // Top matches only, already sorted closest-first by search() (ascending
        // cosine distance). A thousand-entry store still returns ~10 rows.
        int cap = limit < 10 ? limit : 10;
        for (const auto& h : mem::vectors().search(qv, cap)) {
          JsonObject o = arr.add<JsonObject>();
          o["id"] = h.id; o["content"] = h.content;
          o["importance"] = h.importance; o["distance"] = h.distance;
        }
        d["mode"] = "search";
      }
    } else {
      // Browse: getAll() is importance-desc; window [offset, offset+limit).
      const auto all = mem::vectors().getAll();
      for (int i = offset; i < (int)all.size() && i < offset + limit; i++) {
        const auto& e = all[(size_t)i];
        JsonObject o = arr.add<JsonObject>();
        o["id"] = e.id; o["content"] = e.content;
        o["importance"] = e.importance; o["permanent"] = e.permanentFlag;
        o["source"] = e.source; o["ttlHours"] = e.ttlHours;
        o["tsHours"] = e.createdAtHours;          // wall-hours (epoch/3600 once synced)
        o["lastRecallHours"] = e.lastRecallHours; // 0 = never recalled
        o["creator"] = e.creatorFlag;             // CUM-406: preserved by restore (prune-exempt)
        // CUM-406: the int8 embedding, base64. backup_device.py records whole rows,
        // so this rides the backup with no tool change and makes restore lossless +
        // fully offline (no re-embed, no matching-model dependency). The dashboard
        // ignores the field. Empty only for a legacy vector stored without one.
        o["vec"] = agent::memory::restore::b64EncodeVec(e.vec);
        // Which conversation this memory belongs to (CUM-232). The raw ns is the
        // stable key; nsLabel is the owner-friendly name shown in the browse row.
        o["ns"] = e.ns.empty() ? std::string(nimbus::orch::kOwnerNs) : e.ns;
        o["nsLabel"] = nsLabelFrom(tenants, e.ns);
      }
      d["mode"] = "browse";
      d["offset"] = offset;
      d["limit"] = limit;
    }
    d["total"] = mem::vectors().size();
  }
  // A limit=100 page now carries per-row embeddings (tens of KB) - stream it out of
  // PSRAM so it never lands on the scarce internal heap.
  sendJsonPsram(r, d);
}

// ---- GET /api/mem/nsusage ----
// Per-namespace usage rollup (CUM-232): one row per namespace the vector store
// holds, with the entry count and permanent-pin count (from the same seams the
// write quota uses) against that namespace's effective quota. Read-only - it never
// touches engine state. Recall stays strictly per-principal (vector memory is never
// shared), so this owner-only view is the one place the isolation is made visible.
void handleNsUsageGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  // Snapshot tenants BEFORE the memory lock (its own lock; keep them un-nested).
  const auto tenants = agent::orchestrator::tenantSnapshot();
  JsonDocument d;
  JsonArray arr = d["namespaces"].to<JsonArray>();
  int total = 0;
  {
    mem::WebLock card;   // usageByNamespace reads the shared VectorMemory
    if (!card) return net::admission::sendCardBusy(r);
    for (const auto& u : mem::vectors().usageByNamespace()) {
      nimbus::orch::Role role; nimbus::orch::Quota q;
      nsRoleQuota(tenants, u.ns, role, q);
      JsonObject o = arr.add<JsonObject>();
      o["ns"]        = u.ns;
      o["label"]     = nsLabelFrom(tenants, u.ns);
      o["role"]      = nimbus::orch::roleName(role);
      o["count"]     = u.count;
      o["pins"]      = u.pins;
      o["maxVectors"] = q.maxVectors;   // 0 = no limit
      o["maxPins"]    = q.maxPins;      // 0 = no limit
    }
    total = mem::vectors().size();
  }
  d["total"] = total;
  String out; serializeJson(d, out);
  sendJson(r, 200, out);
}

// ---- POST /api/mem/vector  op=delete|flush|flushnp|dedupe|permanent|temporary ----
void handleVectorPost(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
  String op = qparam(r, "op");
  String id = qparam(r, "id");
  mem::WebLock card;   // op + persist + size all touch VectorMemory (shared with the turn task)
  if (!card) return net::admission::sendCardBusy(r);
  int n = 0; bool ok = true;
  if (op == "delete")         ok = mem::vectors().remove(std::string(id.c_str()));
  else if (op == "permanent") ok = mem::vectors().markPermanent(std::string(id.c_str()));
  else if (op == "temporary") ok = mem::vectors().markTemporary(std::string(id.c_str()));  // unpin
  else if (op == "flush") {
    // Enforce the typed confirm SERVER-side, not just in the browser: a stale
    // scripted tab or reused Config-QR link shouldn't be able to wipe every
    // memory (permanent ones included) on the token alone.
    if (qparam(r, "confirm") != "DELETE") { sendJson(r, 400, "{\"error\":\"confirm phrase required\"}"); return; }
    n = mem::vectors().flushAll();
  }
  else if (op == "flushnp")   n = mem::vectors().flushNonPermanent();
  else if (op == "dedupe")    n = mem::vectors().deduplicate();
  else { sendJson(r, 400, "{\"error\":\"unknown op\"}"); return; }
  mem::persistVectors();
  JsonDocument d; d["ok"] = ok; d["affected"] = n; d["total"] = mem::vectors().size();
  String out; serializeJson(d, out); sendJson(r, 200, out);
}

// ---- scratchpad ----
void handleScratchGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  mem::WebLock card;   // Scratchpad is shared with the turn task
  if (!card) return net::admission::sendCardBusy(r);
  Scratchpad& sp = mem::scratchpad();
  JsonDocument d;
  d["active"] = sp.activeTask();
  const Tier tiers[3] = {Tier::Short, Tier::Mid, Tier::Long};
  const char* names[3] = {"short", "mid", "long"};
  for (int i = 0; i < 3; i++) {
    JsonArray a = d[names[i]].to<JsonArray>();
    for (const auto& it : sp.items(tiers[i])) a.add(it);
  }
  String out; serializeJson(d, out); sendJson(r, 200, out);
}

// POST /api/mem/scratchpad - proxied through the memory.scratchpad tool so the
// caps/validation are identical to the model's path. Body carries the tool args.
// A change whose save did not land answers 507 storage_full (the SaveScope sees the
// scratchpad file's failure in the persist ledger) with the tool's result as "msg":
// the change stays until restart, and the result says so. The scratchpad lives in a
// flash file, so a full NVS partition neither fails the save nor adds that note.
void handleScratchPost(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Engine 2 has no scratchpad (PRD section 9): the earlier engine's is exported once to
  // export-pre-v2/scratchpad.md and kept read-only here (lane E2-Z3, G83).
  sendJson(r, 410, "{\"error\":\"The scratchpad is the earlier engine's only. It was exported to "
                   "export-pre-v2/scratchpad.md.\"}");
  return;
#endif
  nimbus::sys::SaveScope save;
  mem::WebLock card;   // memory.scratchpad dispatch + persist mutate the shared Scratchpad
  if (!card) return net::admission::sendCardBusy(r);
  JsonDocument args;
  args["action"]    = qparam(r, "action", "view");
  if (r->hasParam("tier", true)) args["tier"] = qparam(r, "tier");
  if (r->hasParam("text", true)) args["text"] = qparam(r, "text");
  // The web scratchpad panel is the token-authenticated owner surface.
  // Aggregate init would leave role = Role::Unknown (the struct's safe default)
  // and permsFor(Unknown) denies everything - this surface is the token-holding
  // owner, so build it through the helper that sets a role.
  const nimbus::orch::Principal who = nimbus::orch::principalForRole(
      "web", nimbus::orch::Role::Admin);
  // The tool saves a change itself and reports a failed save in its message
  // ("kept until restart only (saving failed)"); the route's SaveScope answers 507
  // storage_full when that save did not land, carrying the message.
  ToolResult res = mem::registry().dispatch("memory.scratchpad", args.as<JsonObjectConst>(), who);
  if (res.success && save.failed()) {
    sendJson(r, nimbus::store::kStorageFullStatus, String(nimbus::store::storageFullJson(res.output).c_str()));
    return;
  }
  JsonDocument d; d["ok"] = res.success; d["msg"] = res.success ? res.output : res.error;
  String out; serializeJson(d, out); sendJson(r, res.success ? 200 : 400, out);
}

// ---- config ----
void handleConfigGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  MemConfig& c = mem::config();
  JsonDocument d;
  d["retrieval_count"]     = c.retrievalCount;
  d["relevance_threshold"] = c.relevanceThreshold;
  d["decay_factor"]        = c.decayFactor;
  d["max_context_bytes"]   = c.maxContextBytes;
  d["max_vectors"]         = c.maxVectors;
  d["recency_half_life_hours"] = c.recencyHalfLifeHours;
  d["mmr_lambda"]          = c.mmrLambda;
  String out; serializeJson(d, out); sendJson(r, 200, out);
}
void handleConfigPut(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
  nimbus::sys::SaveScope save;
  mem::WebLock card;   // MemConfig is read by the turn task (recall); applyConfig touches the VDB
  if (!card) return net::admission::sendCardBusy(r);
  {
    MemConfig& c = mem::config();
    if (r->hasParam("retrieval_count", true))     c.setRetrievalCount(qparam(r, "retrieval_count").toInt());
    if (r->hasParam("relevance_threshold", true)) c.setRelevanceThreshold(qparam(r, "relevance_threshold").toFloat());
    if (r->hasParam("decay_factor", true))        c.setDecayFactor(qparam(r, "decay_factor").toFloat());
    if (r->hasParam("max_context_bytes", true))   c.setMaxContextBytes(qparam(r, "max_context_bytes").toInt());
    if (r->hasParam("max_vectors", true))         c.setMaxVectors(qparam(r, "max_vectors").toInt());
    if (r->hasParam("recency_half_life_hours", true)) c.setRecencyHalfLifeHours(qparam(r, "recency_half_life_hours").toInt());
    if (r->hasParam("mmr_lambda", true))          c.setMmrLambda(qparam(r, "mmr_lambda").toFloat());
    mem::applyConfig();   // push the (possibly new) cap into the VDB engine
  }
  // Survive reboot (the knobs used to silently reset); a save that did not land is a
  // 507, never the config echo that would read as saved.
  if (!mem::persistMemConfig() || save.failed()) {
    sendJson(r, nimbus::store::kStorageFullStatus, String(nimbus::store::storageFullJson().c_str()));
    return;
  }
  handleConfigGet(r);
}

// ---- episodic ----
void handleEpisodicGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  mem::WebLock card;   // episodic query/count shared with the turn task's captureMessage
  if (!card) return net::admission::sendCardBusy(r);
  MsgQuery q;
  q.limit = qparam(r, "limit", "50").toInt();
  if (q.limit <= 0 || q.limit > 200) q.limit = 50;
  MsgKind k;
  if (r->hasParam("kind") && kindFromName(qparam(r, "kind").c_str(), k)) { q.haveKind = true; q.kind = k; }
  if (r->hasParam("session")) q.sessionId = std::string(qparam(r, "session").c_str());
  if (r->hasParam("text")) q.textContains = std::string(qparam(r, "text").c_str());
  // Time window, relative hours-ago (Glass Box A3 - the store's absolute bounds
  // were implemented but never plumbed): sinceh=24 => the last day only;
  // beforeh=2 => exclude the last two hours (paging older history).
  {
    const uint32_t nowH = mem::nowHours();
    long sh = r->hasParam("sinceh") ? qparam(r, "sinceh").toInt() : 0;
    long bh = r->hasParam("beforeh") ? qparam(r, "beforeh").toInt() : 0;
    if (sh > 0 && nowH > 0) q.sinceHours = nowH > (uint32_t)sh ? nowH - (uint32_t)sh : 1;
    if (bh > 0 && nowH > 0) q.beforeHours = nowH > (uint32_t)bh ? nowH - (uint32_t)bh : 1;
  }

  // v4.0.0 deep history: `before` pages (row id, or the "<day>:<off>" byte
  // cursor the previous page returned); `cold=1` opts into reading day-streams
  // below the boot-scan index. Off by default - the dashboard's default view
  // stays a zero-read RAM answer.
  if (r->hasParam("before")) q.before = std::string(qparam(r, "before").c_str());
  if (r->hasParam("cold")) q.coldScan = qparam(r, "cold").toInt() != 0;

  // The DOCUMENT (200 rows x ~1 KB of copied strings) must itself live in PSRAM
  // - serializing to a PSRAM buffer alone still built the ~150-200 KB node pool
  // on internal heap (prism Release-A finding, HIGH).
  JsonDocument d(&agent::PsramJsonAllocator::instance());
  JsonArray arr = d["messages"].to<JsonArray>();
  nimbus::orch::EpiQueryInfo qinfo;
  for (const auto& m : mem::episodic().query(q, &qinfo)) {
    JsonObject o = arr.add<JsonObject>();
    o["id"] = m.id; o["session"] = m.sessionId; o["ts"] = m.tsHours;
    o["role"] = m.role; o["kind"] = kindName(m.kind);
    o["text"] = m.text; o["blob"] = m.blobPath;
    o["tags"] = m.tags;   // "from:<sender>" on user rows (unified chat label)
    // Channel is DERIVED from the sessionId (== the routing chatId): the pseudo
    // channels are literal, anything else is a Telegram chat id. Serves the
    // unified chat view's per-bubble channel chip with zero storage change.
    o["channel"] = (m.sessionId == "web")    ? "web"
                 : (m.sessionId == "voice")  ? "voice"
                 : (m.sessionId == "serial") ? "serial"
                 : (m.sessionId == "system") ? "system"
                                             : "telegram";
  }
  d["total"] = mem::episodic().messageCount();
  // false while older rows on the card are still being indexed after a restart
  // (or the index stopped at its cap): `total` is then a lower bound, not the store.
  d["indexComplete"] = mem::episodicIndexComplete();
  // Say how far back this answer actually looked - "no results" from a bounded
  // read is not the same claim as "it never happened".
  d["searchedTo"]  = nimbus::orch::AppendLogEpisodicStore::civilDate(qinfo.searchedToDay);
  d["olderExists"] = qinfo.olderExists;
  d["nextBefore"]  = qinfo.nextBefore;
  d["coldFiles"]   = qinfo.coldFiles;   // what the deep read actually cost
  d["coldBytes"]   = (unsigned long)qinfo.coldBytes;
  // `text` uses the shared word rule (any word matches; 2+ words rank best-first
  // and keep only the best `limit`): rows that matched in the range searched,
  // which can exceed the rows returned.
  d["matched"]     = qinfo.matched;
  // PSRAM + chunked (Glass Box A4 hardening): with trace rows a 200-row response
  // reaches ~150-200 KB - serializing into an internal-heap String here would
  // spike the AsyncTCP task straight through the TLS danger floor. Serialize
  // once into PSRAM and stream it out, same pattern as /api/lastturn.
  sendJsonPsram(r, d);
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
#define NIMBUS_E1_TOOL_ROWS 1   // the device.*, connector and Tavily rows are engine 1's (E2-P-SURF)
#endif

// ---- GET /api/tools ----
// The live on-device tool surface, straight from the MCP registry manifest (so it
// never drifts from what the orchestrator actually advertises to the model + what
// an external MCP client sees over POST /mcp). memory.* + session.* live here;
// device actions (led/tts/reboot/config) travel the turn contract's device[] path
// rather than the registry, so they are listed separately as a static note in the
// UI. Read-only, no secrets.
// Dynamic + COMPLETE tools view (P7): the registry tools (with a rides_loop flag),
// the always-available orch_turn device actions, the on-device skill capsules, and
// the provider-side connectors with availability tags - grouped so the Tools tab
// and the model see one honest, non-stale list.
// Provider-side connectors, with a "<provider> only" availability tag. The Info
// array is String-heavy; keep it small + skip it entirely under heap pressure so
// the diagnostic endpoint can NEVER crash the async task on a tight device (an
// Info[12] on the small AsyncTCP stack + a big doc reset the connection at ~18 KB
// free - prism/on-device). The registry tools are the important part.
void addConnectorRows(JsonArray& arr, const ProviderState& ps, const char* kUnavail) {
  auto add = [&](const char* name, const char* desc, const char* tag, const char* avail) {
    JsonObject o = arr.add<JsonObject>();
    o["group"] = "connector"; o["name"] = name; o["description"] = desc;
    if (tag && tag[0]) o["tag"] = tag;
    o["rides_loop"] = false;
    if (avail) o["availability"] = avail;
  };
  if (ESP.getFreeHeap() <= 30000) {
    add("(connectors hidden)",
        "Device memory is momentarily low - connector rows are omitted to keep this "
        "endpoint safe. Reload in a moment.", "low memory", nullptr);
    return;
  }
  // HEAP, not stack - the AsyncTCP stack is the one an Info[12] already reset
  // (see above); and the old Info[4] cap silently hid every connector past
  // the fourth from this dashboard (see kMaxConnectors in connectors.h).
  std::unique_ptr<agent::connectors::Info[]> ci(
      new (std::nothrow) agent::connectors::Info[agent::connectors::kMaxConnectors]);
  const int nc = ci ? agent::connectors::list(ci.get(), agent::connectors::kMaxConnectors) : 0;
  for (int i = 0; i < nc; i++) {
    String tag = ci[i].prov + " " + ci[i].kind + (ci[i].enabled ? "" : " (disabled)");
    // Classify this connector by the same rule the model's catalog states in
    // prose: on the current host provider (callable directly) vs another
    // provider (spawn a sub-agent) vs unkeyed/disabled/sign-in-failed.
    ConnectorInfo cw;
    cw.name        = std::string(ci[i].name.c_str());
    cw.prov        = std::string(ci[i].prov.c_str());
    cw.kind        = std::string(ci[i].kind.c_str());
    cw.type        = std::string(ci[i].type.c_str());
    cw.connectorId = std::string(ci[i].connectorId.c_str());
    cw.hasToken    = ci[i].tok.length() > 0;
    cw.hasOauth    = ci[i].hasOauth;
    cw.enabled     = ci[i].enabled;
    // Same derivation the model catalog, wire attach, and /api/connectors use, so a
    // Mistral Studio connector reads "reachable" here only once it is authenticated
    // in the owner's Mistral account (not merely because it has no device signal).
    cw.auth        = agent::connectors::connectorAuthState(cw);
    add(ci[i].name.c_str(),
        "Provider-side connector - the cloud provider runs it for the model.",
        tag.c_str(), capScopeSlug(connectorScope(cw, ps)));
  }
  (void)kUnavail;
}

// The rows only engine 1 has (E2-P-SURF): the turn contract's device actions, the provider connectors and the
// Tavily hint. On an engine-2 image both are empty: its tools are the registry's.
template <class G>
void addTurnContractRows(G& grp, const char* kDirect) {
#ifdef NIMBUS_E1_TOOL_ROWS
  grp("device", "device.*", ORCH_D_DEVICE, "turn contract", false, kDirect);
  grp("device", "device.led", "Ring pattern: solid/spinner/pulse/flash/rainbow + RGB + brightness", "turn action", false, kDirect);
  grp("device", "device.lights", "Turn the ring on (full) or off", "turn action", false, kDirect);
  grp("device", "device.config", "Adjust ring level, brightness, theme, power profile, voice", "turn action", false, kDirect);
  grp("device", "device.tts", "Speak text to the owner (Telegram voice / desk speaker)", "turn action", false, kDirect);
#endif
  (void)grp;
  (void)kDirect;
}

template <class G>
void addConnectorTail(JsonArray& arr, const ProviderState& ps, const char* kUnavail, G& grp) {
#ifdef NIMBUS_E1_TOOL_ROWS
  addConnectorRows(arr, ps, kUnavail);
  // The same live gate the registry listing uses (CUM-508), so this hint and the web.search row never disagree.
  if (!mem::registry().gateOpen("web.search"))
    grp("connector", "web.search (Tavily)", "Live web search - add a Tavily key to enable.",
        "needs Tavily key", false, kUnavail);
#endif
  (void)arr;
  (void)ps;
  (void)kUnavail;
  (void)grp;
}

void handleToolsGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  mem::WebLock card;   // the stored skills are read off the card: tried (web_guard.h)
  if (!card) return net::admission::sendCardBusy(r);
  JsonDocument d;
  JsonArray arr = d["tools"].to<JsonArray>();   // create ONCE - .to<>() clears on each call
  // availability (CUM-159): where each capability is reachable from -
  // "orchestrator-direct" (the head calls it), "subsessions-only" (only a spawned
  // sub-agent can), or "unavailable". Registry + device rows are always the head's
  // own; connectors are classified per provider by connectorScope() below.
  ProviderState ps;
  ps.openaiKeyed    = agent::store::hasOpenaiKey();
  ps.anthropicKeyed = agent::store::hasAnthropicKey();
  ps.mistralKeyed   = agent::store::hasMistralKey();
  ps.currentHost    = std::string(agent::store::resolvedOrchHost().c_str());
  // Lane CONN: the head model gates the direct/subsessions badge (mistral-large-4-0
  // refuses Mistral's connectors), so the Capabilities table must know it.
  ps.headModel      = std::string(agent::store::orchModel(ps.currentHost.c_str()).c_str());
  const char* kDirect  = capScopeSlug(CapScope::OrchestratorDirect);
  const char* kUnavail = capScopeSlug(CapScope::Unavailable);
  auto grp = [&](const char* group, const char* name, const char* desc,
                 const char* tag, bool loop, const char* avail) {
    JsonObject o = arr.add<JsonObject>();
    o["group"] = group; o["name"] = name; o["description"] = desc;
    if (tag && tag[0]) o["tag"] = tag;
    o["rides_loop"] = loop;
    if (avail) o["availability"] = avail;   // static slug (capScopeSlug) or nullptr
  };
  // Registry tools (memory.*/session.*/web.search/system.health/skill.*/reply.*):
  // the head orchestrator's own surface (loop or turn contract) - direct.
  for (const auto& t : mem::registry().manifest())
    grp("registry", t.name.c_str(), t.description.c_str(), "",
        agent::orchestrator::toolRidesLoop(t.name), kDirect);
  // orch_turn device actions - always available via the turn contract (not the loop).
  // One authoritative doc row generated from the ORCH_D_DEVICE macro - the same
  // string the model's schema carries, so this list can never drift from the wire
  // (the four rows below are just friendly headings).
  addTurnContractRows(grp, kDirect);
  // Skill capsules (readable via skill.get; stored skills also inject at spawn).
  // Rendered in their own panel, not the availability-badged tool table. Both engines
  // (lane E2-Z3, G93): engine 2 reads a stored skill with read_file skills/<id>.md.
  const auto skillTag = [](const agent::SkillMeta& c) {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
    std::string tag = c.builtin() ? "skill.get" : c.source + " skill.get";
#else
    std::string tag = "read_file skills/" + c.id + ".md";
#endif
    if (!c.builtin() && c.origin == "agent")
      tag += c.approved ? " agent" : " agent pending";
    if (c.pendingEdit) tag += " edit pending";
    return tag;
  };
  for (const auto& c : agent::skills::list())
    grp("skill", ("skill:" + c.id).c_str(), c.title.c_str(), skillTag(c).c_str(), false, nullptr);
  addConnectorTail(arr, ps, kUnavail, grp);
  d["count"] = d["tools"].as<JsonArray>().size();
  String out; serializeJson(d, out); sendJson(r, 200, out);
}

// ---- embed config (SET-ONCE) ----
void handleEmbedCfgGet(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;  // strict gate (owner R2)
  mem::WebLock card;   // reads vectors().size()
  if (!card) return net::admission::sendCardBusy(r);
  JsonDocument d;
  d["provider"] = agent::store::embedProvider();
  d["model"]    = agent::store::embedModel();
  d["dims"]     = agent::store::embedDims();
  d["locked"]   = agent::store::embedLocked();
  d["vectors"]  = mem::vectors().size();
  String out; serializeJson(d, out); sendJson(r, 200, out);
}
// The embedding providers the device can use.
bool embedProviderOk(const String& p) { return p == "openai" || p == "mistral" || p == "cumulo"; }

// POST embedverify: run a REAL embeddings API call with a CANDIDATE provider/model/
// dims (owner: "once replaced, a quick real api call to validate"). Saves nothing -
// the UI calls this first and only proceeds to save if the config actually works.
void handleEmbedVerify(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
  String provider = qparam(r, "provider", "openai");
  String model    = qparam(r, "model");
  int dims        = qparam(r, "dims", "0").toInt();
  if (!embedProviderOk(provider)) { sendJson(r, 400, "{\"ok\":false,\"error\":\"provider must be openai|mistral|cumulo\"}"); return; }
  if (!model.length()) { sendJson(r, 400, "{\"ok\":false,\"error\":\"model required\"}"); return; }
  String err;
  auto v = agent::embeddings::embedWith("nimbus embedding check", err, provider, model, dims);
  JsonDocument d;
  d["ok"]   = !v.empty();
  d["dims"] = (int)v.size();
  if (!v.empty()) d["provider"] = provider, d["model"] = model;
  else            d["error"]    = err;
  String out; serializeJson(d, out); sendJson(r, v.empty() ? 400 : 200, out);
}

// Point the live vector store (and its cold archive) at a new width. The cold store
// follows the live width, the same rule boot applies (memory_subsystem begin()):
// archived vectors of another width can never be searched or restored again, and
// the memory tools would name the wrong width. Caller holds mem::Lock.
void applyEmbedWidthLocked(int dims) {
  mem::vectors().configure(dims);
  if (mem::archive().dims() != dims) {
    mem::archive().flushAll();
    mem::archive().configure(dims);
  }
}

// POST embedcfg: refuse a change while locked UNLESS reset=1, which WIPES the VDB
// (the destructive set-once path). This is the server-side guard behind the UI
// warning - a change can never silently strand incomparable vectors.
void handleEmbedCfgPost(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;   // can WIPE the VDB - gate it
  String provider = qparam(r, "provider", "openai");
  String model    = qparam(r, "model");
  int dims        = qparam(r, "dims", "256").toInt();
  bool reset      = qparam(r, "reset") == "1";
  if (!embedProviderOk(provider)) { sendJson(r, 400, "{\"error\":\"provider must be openai|mistral|cumulo\"}"); return; }
  if (!model.length()) { sendJson(r, 400, "{\"error\":\"model required\"}"); return; }

  static const char* kLocked =
      "{\"error\":\"embed config is locked (vectors exist). Pass reset=1 to WIPE the vector memory and re-set it.\"}";
  if (agent::store::embedLocked() && !reset) {
    sendJson(r, 409, kLocked);
    return;
  }
  // dims=0 means "the model's own width" (the UI's "0 = provider default"). The
  // vector store needs a fixed width before its first vector, so resolve it now with
  // one live call (outside the memory lock, like every TLS call) instead of storing
  // 0: that configured a 256-wide store no 1024/1536-wide model could fill, so every
  // memory write was refused (CUM-469, mistral-embed is fixed at 1024).
  if (dims <= 0) {
    String err;
    auto v = agent::embeddings::embedWith("nimbus embedding check", err, provider, model, 0);
    if (v.empty()) {
      const String msg = String("Couldn't read the model's embedding size (") + err +
                         "). Set Dimensions and try again.";
      JsonDocument e;
      e["error"] = msg;
      String out; serializeJson(e, out); sendJson(r, 400, out);
      return;
    }
    dims = (int)v.size();
  }
  {
    mem::WebLock card;   // WIPE + reconfigure the VDB atomically wrt the turn task
    if (!card) return net::admission::sendCardBusy(r);
    // Re-check under the lock: the dims=0 call above can take seconds, and a turn may
    // have stored the first vector meanwhile. Re-widening a store that holds vectors
    // without the wipe would leave them at the old width (search reads past them and
    // the next persist writes a blob boot rejects).
    if (!reset && (agent::store::embedLocked() || mem::vectors().size() > 0)) {
      sendJson(r, 409, kLocked);
      return;
    }
    // Store the new config FIRST (CUM-479). On a full NVS it does not land - the
    // store puts back any part that did, so the stored config stays whole - and then
    // nothing below may run: a reset must never wipe the owner's memories for a config
    // that was not saved. Under the lock no turn can store a vector between this write
    // and the wipe (a turn's embedding gives the lock up for its request, but stores only
    // after taking it back, and the store refuses a vector of another width); only a
    // power cut in that window could leave old-width vectors under the new config, which
    // a second reset=1 clears.
    if (!agent::store::setEmbedConfig(provider, model, dims)) {
      sendJson(r, nimbus::store::kStorageFullStatus, nimbus::store::storageFullJson().c_str());
      return;
    }
    if (reset) {
      mem::vectors().flushAll();
      mem::persistVectors();
      // A failed unlock after the wipe is benign (a locked, empty store re-locks on
      // its first embed anyway) and must not turn a completed save into a 507.
      agent::store::setEmbedLocked(false);
    }
    applyEmbedWidthLocked(dims);
    mem::noteEmbedConfigChanged();   // a new config: try embeddings again at once
  }
  handleEmbedCfgGet(r);
}

}  // namespace

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// E2-Z8 (ruling 132 item 2): what the LAN /mcp answers itself on engine 2. memory.search: engine 1's search of
// the connection's own memories (it has no conversation and no notes). memory.write: a note held on the
// owner's pending shelf (origin tainted: outside content), never one that takes effect by itself.
nimbus::orch::McpLocal lanLocal(const nimbus::orch::Principal& lan) {
  nimbus::orch::McpLocal l;
  l.search = [lan](const std::string& q, bool& failed) {
    std::string out;
    failed = !agent::historydev::lanMemorySearch(lan, q, out);
    return out;
  };
  l.holdNote = [](const std::string& key, const std::string& content, bool& failed) {
    ArduinoJson::JsonDocument args;
    args["op"] = "set";
    args["key"] = key;
    args["value"] = content;
    const nimbus::orch::Principal owner = nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin);
    const nimbus::orch::ToolResult r = agent::notesdev::notebook().keep(args.as<ArduinoJson::JsonObjectConst>(), owner,
                                                                        nimbus::orch::notes::Origin::Tainted);
    failed = !r.success;
    return r.success ? r.output : r.error;
  };
  // E2-Z21 (G39): engine 1's other LAN names (files.search, skill.get, memory.episodic, memory.archive search
  // and list), each read for the connection's own namespace as engine 1's LAN rows let it; memory.update,
  // memory.pin and an archive restore go through holdNote above, held for the owner.
  l.fileSearch = [lan](const std::string& q, const std::string& project, bool& failed) {
    std::string out;
    failed = !agent::historydev::lanFileSearch(lan, q, project, out);
    return out;
  };
  l.skillGet = [](const std::string& id, bool& failed) {
    std::string out;
    failed = !agent::skillsdev::skillBody(id, out);
    return failed ? std::string("unknown skill id (call skill_list)") : out;
  };
  l.readMemory = [lan](const std::string& name, const std::string& args, bool& failed) {
    std::string out;
    failed = !agent::historydev::lanReadMemory(lan, name, args, out);
    return out;
  };
  return l;
}
#endif

void registerMemoryRoutes(AsyncWebServer& server) {
  server.on("/api/mem/stats",      HTTP_GET,  handleStats);
  server.on("/api/mem/vector",     HTTP_GET,  handleVectorGet);
  server.on("/api/mem/nsusage",    HTTP_GET,  handleNsUsageGet);
  server.on("/api/mem/vector",     HTTP_POST, handleVectorPost);
  server.on("/api/mem/scratchpad", HTTP_GET,  handleScratchGet);
  server.on("/api/mem/scratchpad", HTTP_POST, handleScratchPost);
  server.on("/api/mem/config",     HTTP_GET,  handleConfigGet);
  server.on("/api/mem/config",     HTTP_PUT,  handleConfigPut);
  server.on("/api/mem/episodic",   HTTP_GET,  handleEpisodicGet);
  server.on("/api/tools",          HTTP_GET,  handleToolsGet);
  server.on("/api/mem/embedcfg",   HTTP_GET,  handleEmbedCfgGet);
  server.on("/api/mem/embedcfg",   HTTP_POST, handleEmbedCfgPost);
  server.on("/api/mem/embedverify",HTTP_POST, handleEmbedVerify);

  // GET /api/mem/blob?path=/mem/blobs/<hash>.txt - the FULL text behind a
  // clipped trace row (Glass Box P4). The model has results.get for this; the
  // owner's web UI had nothing, so a >1 KB tool result was unreadable.
  // WARNING: The path comes from the client, so it is hard-validated: it must sit
  // directly under /mem/blobs, carry no traversal, and match the flat
  // <name>.<ext> shape the blob store writes. Served as text/plain with nosniff
  // so a stored .txt can never be interpreted as markup on this origin.
  server.on("/api/mem/blob", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!r->hasParam("path")) { r->send(400, "text/plain", "path required"); return; }
    const String p = r->getParam("path")->value();
    const char* kPrefix = "/mem/blobs/";
    if (!p.startsWith(kPrefix) || p.indexOf("..") >= 0 ||
        p.indexOf('/', (int)strlen(kPrefix)) >= 0) {
      r->send(400, "text/plain", "bad path");
      return;
    }
    // The card is read under its lock like every other card user; on the web task the
    // lock is only tried (web_guard.h). The read is capped at 512 KB (well under a second).
    mem::WebLock card;
    if (!card) return net::admission::sendCardBusy(r);
    File f = agent::memory::dataFs().open(p, FILE_READ);
    if (!f) { r->send(404, "text/plain", "This item was removed to save space."); return; }
    const size_t n = f.size();
    char* raw = (n && n < 512 * 1024) ? (char*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM) : nullptr;
    if (!raw) { f.close(); r->send(507, "text/plain", "too large to display"); return; }
    const size_t got = f.read((uint8_t*)raw, n);
    f.close();
    if (got != n) { free(raw); r->send(500, "text/plain", "read failed"); return; }
    std::shared_ptr<char> body(raw, free);
    AwsResponseFiller fill = net::admission::bufferFiller(body, n);
    if (!net::admission::admit(r, n, /*html=*/false, fill)) return;   // internal-SRAM admission
    AsyncWebServerResponse* res = r->beginChunkedResponse("text/plain; charset=utf-8", fill);
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("X-Content-Type-Options", "nosniff");
    r->send(res);
  });

  // GET /api/log - the agent RAM log ring, plain text. Lets a network-dependent
  // failure (STT "didn't catch that", turn errors) be diagnosed over HTTP without
  // opening serial (which would drop the WiFi being diagnosed).
  // SIZE: the ring is logring::kCap = 1280 BYTES (agent_log.h), roughly a dozen
  // lines - not the "~2.5 KB" this comment used to claim. That matters to anyone
  // diagnosing over this endpoint: at a couple of log lines per second the whole
  // window turns over in seconds, so poll continuously and reassemble rather than
  // acting once after the fact, or the evidence is already evicted. It is also a
  // BYTE ring with no line alignment (store() copies bytes and wraps mid-line), so
  // the OLDEST line in a tail is usually a fragment; anchor any parsing on a full
  // line prefix rather than on a trailing field, which a fragment can still carry.
  server.on("/api/log", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate (owner R2)
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "text/plain", agent::agentLogTail());
    res->addHeader("Cache-Control", "no-store");
    // Durable-log meta (CUM-407/CUM-409): lines the durable log dropped under card-lock
    // contention (never a silent loss - also recorded in the log itself), and bytes written
    // to the durable log this boot (flash-wear watch). Headers, so the body stays the RAM
    // ring byte-for-byte. The skipped count is a lock-free atomic.
    res->addHeader("X-Log-Durable-Skipped", String(nimbus::errlog::durableSkipped()));
    {
      // durableBytes reads the writer under the card lock: tried, and the header is left
      // out while a turn's tool holds the card (web_guard.h).
      mem::WebLock card;
      if (card) res->addHeader("X-Log-Durable-Bytes", String((unsigned long)nimbus::errlog::durableBytes()));
    }
    r->send(res);
  });

  // GET /api/sdprobe - re-attempt the SD mount and report, so a user can RESEAT the
  // card and re-check without reflashing. solide::storage::begin() retries whenever
  // it isn't already mounted; a cardType of 0 (CARD_NONE) means the card never
  // answered on the SPI bus (not a format issue - reseat / check the slot).
  server.on("/api/sdprobe", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate (owner R2)
    // This endpoint MUTATES the storage tier (re-mount + promote + repoint), so -
    // like every other endpoint - it is token-gated (prism 2026-07-12: it was an
    // unauthenticated GET). The gate above is unconditional, so there is no longer an
    // unauthenticated read-only path here; `authed` stays in the response as a constant
    // true purely so the shape doesn't change.
    // Two mutate cases: (a) a card DEMOTED mid-run (cold joint / pull) - promoteSd()
    // re-mounts + probes + re-wires the SD tier fully; (b) no card at boot - the
    // legacy late-mount (setDataFs) routes data to a freshly-inserted card.
    bool promoted = false, ok;
    int ct;
    unsigned long long totalMB, freeMB;
    {
      // Hold the memory Lock across ALL SD-bus access on this web task: begin()/late-mount
      // and the freeMB() FAT scan (SD.usedBytes) both drive the non-reentrant SD/SPI bus,
      // which the main loop's tickSdHealth() also probes - same race the promoteSd() fix
      // closed, one level up (prism residual). promoteSd() takes the same recursive Lock
      // internally; nesting is safe.
      mem::WebLock card;   // tried, never waited for, on the web task (web_guard.h)
      if (!card) return net::admission::sendCardBusy(r);
      promoted = agent::memory::sdLost() && agent::memory::promoteSd();
      ok = solide::storage::begin();
      // Late mount onto the card begin() mounted: on an SDMMC board that is SD_MMC,
      // never the raw SD global (never begun there, so every write would fail).
      if (ok && !agent::memory::haveSd()) agent::memory::setDataFs(solide::storage::activeFs());
      ct = (int)solide::storage::cardType();   // SD or SD_MMC, whichever this board mounts
      totalMB = (unsigned long long)solide::storage::cardSizeMB();
      freeMB = (unsigned long long)solide::storage::freeMB();
    }
    // The SD tier just came back - ask the sfx task to re-count its clip
    // variants (sets a flag it services on its own task; single-writer safe).
    if (promoted) ::sfx::refreshConfig();
    char body[288];
    snprintf(body, sizeof(body),
             "{\"ok\":%s,\"cardType\":%d,\"totalMB\":%llu,\"freeMB\":%llu,"
             "\"sdLost\":%s,\"promoted\":%s,\"authed\":true,\"hint\":\"%s\"}",
             ok ? "true" : "false", ct, totalMB, freeMB,
             agent::memory::sdLost() ? "true" : "false",
             promoted ? "true" : "false",
             ok ? "mounted" : ct == 0 ? nimbus::sdNotAnsweringProbeHint()   // E2-B4: the power first
                                      : "card seen but FAT mount failed - reformat FAT32");
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", body);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // POST /api/mem/import - the memory RESTORE path (CUM-406). A JSON body
  // ({"kind":"vectors|episodic|scratchpad","dryRun":bool,...}, one artifact per call)
  // is streamed in chunks and handed to memory::restoreImport, which applies it under
  // the memory Lock and persists. Secrets are never in this path - it writes only the
  // memory engines, never NVS/keys.
  //
  // DoS hardening (prism/ruling): auth is checked on the FIRST body chunk, BEFORE any
  // large buffer exists - an unauthenticated caller gets only a tiny header allocated
  // and every byte dropped (no unauth heap growth). The body accumulates into PSRAM
  // (heap_caps_calloc, MALLOC_CAP_SPIRAM) so a legitimate import never grows the scarce
  // internal heap, with a HARD pre-append cap so a straddling chunk can't overshoot.
  // The header + payload are ONE allocation stored in _tempObject, so the framework's
  // raw free() on request teardown reclaims everything (no leak on a mid-body abort),
  // mirroring the src/net/web_files.cpp upload's first-chunk gate.
  server.on("/api/mem/import", HTTP_POST,
            [](AsyncWebServerRequest* r) {
              ImportAcc* acc = static_cast<ImportAcc*>(r->_tempObject);
              if (!acc) {   // no body chunk ran (empty POST): decide by auth
                if (!webAuthOk(r)) { sendJson(r, 401, "{\"ok\":false,\"error\":\"auth required - X-Nimbus-Token\"}"); return; }
                sendJson(r, 400, "{\"ok\":false,\"error\":\"empty body\"}");
                return;
              }
              if (!acc->authed)      { sendJson(r, 401, "{\"ok\":false,\"error\":\"auth required - X-Nimbus-Token\"}"); return; }
              if (acc->oom)          { sendJson(r, 503, "{\"ok\":false,\"error\":\"device low on memory - retry\"}"); return; }
              if (acc->bytes.over)   { sendJson(r, 413, "{\"ok\":false,\"error\":\"import body too large\"}"); return; }
              mem::WebLock card;   // restoreImport applies under the card lock (web_guard.h)
              if (!card) return net::admission::sendCardBusy(r);
              std::string resp = mem::restoreImport(acc->data(), acc->bytes.len);
              sendJson(r, 200, String(resp.c_str()));
              // acc (header + PSRAM payload, one block) is freed by the framework with
              // the request - do not free it here.
            },
            nullptr,
            [](AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t) {
              accumulateJsonBody(r, data, len, index, kImportMaxBody);
            });

  // LAN MCP endpoint: raw JSON-RPC 2.0 body -> memory::handleMcp. The body is a
  // JSON document (not form fields), so it is accumulated across chunks in the
  // request's own _tempObject (per-request, no shared/static state), then the
  // request handler dispatches + responds.
  //
  // DoS hardening (CUM-410): this used to append every chunk into a heap
  // std::string before the token check ran, so an unauthenticated LAN caller
  // could grow the scarce internal heap without bound. It now mirrors the
  // /api/mem/import gate above: auth is decided on the FIRST chunk before any
  // payload buffer exists (unauth -> header-only block, every byte dropped), the
  // payload lives in PSRAM behind a HARD pre-append cap (413 on overflow, never a
  // silent truncation), and header + payload are ONE allocation the framework's
  // raw free() reclaims on teardown, so a mid-body abort no longer leaks.
  server.on("/mcp", HTTP_POST,
            [](AsyncWebServerRequest* r) {
              ImportAcc* acc = static_cast<ImportAcc*>(r->_tempObject);
              // SECURITY (prism): the LAN MCP endpoint mutates memory / drives sub-agents /
              // spends the Tavily key - require the device token (X-Nimbus-Token header).
              if (!acc) {   // no body chunk ran (empty POST): decide by auth
                if (!webAuthOk(r)) { sendJson(r, 401, "{\"error\":\"auth required - X-Nimbus-Token\"}"); return; }
                sendJson(r, 400, "{\"error\":\"empty body\"}");
                return;
              }
              if (!acc->authed)    { sendJson(r, 401, "{\"error\":\"auth required - X-Nimbus-Token\"}"); return; }
              if (acc->oom)        { sendJson(r, 503, "{\"error\":\"device low on memory - retry\"}"); return; }
              if (acc->bytes.over) { sendJson(r, 413, "{\"error\":\"request body too large\"}"); return; }
              std::string body(acc->data(), acc->bytes.len);
              // acc (header + PSRAM payload, one block) is freed by the framework with
              // the request - do not free it here.
              // v3.7.0: the LAN MCP endpoint authenticates with ONE device
              // token and carries no per-caller identity, so it gets its OWN
              // namespace rather than being silently treated as the owner.
              // Making that explicit is the point of the Principal type.
              // ⚠ Build through principalForRole, never aggregate init: `{ns, owner}`
              // leaves role at its Unknown default, which denies every memory
              // tool - a silent regression of the whole LAN MCP surface.
              // A token-authenticated LAN client acts for the device's owner but
              // carries no per-caller identity, so it gets its OWN namespace with
              // User rights rather than the admin's data.
              nimbus::orch::Principal who = nimbus::orch::principalForRole(
                  nimbus::orch::kMcpNs, nimbus::orch::Role::User);
              who.ns = nimbus::orch::kMcpNs;   // its own namespace, not a chat's
              // The dispatch runs under the card lock: tried here, so the handler's own
              // take re-enters (web_guard.h). Busy is the JSON-RPC client's retry.
              mem::WebLock card;
              if (!card) return net::admission::sendCardBusy(r);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
              // Lane E2-Z14: the alias layer rewrites the request and the listing around the dispatch, which
              // stays here, inside this route's WebLock (no callback runs it outside the guard's sight). E2-Z8:
              // memory.search and memory.write are answered here too (lanLocal, ruling 132 item 2).
              bool listing = false;
              std::string resp;
              const nimbus::orch::McpLocal local = lanLocal(who);
              if (!nimbus::orch::mcpLocalAnswer(body, local, resp)) {
                const std::string req = nimbus::orch::mcpAliasRequest(body, listing);
                resp = nimbus::orch::mcpAliasResponse(mem::handleMcp(req, who), listing);
                if (listing) resp = nimbus::orch::mcpWithSearchRow(resp, local);
              }
#else
              std::string resp = mem::handleMcp(body, who);
#endif
              AsyncWebServerResponse* res =
                  nimbus::net::admission::bodyResponse(r, 200, "application/json", resp.c_str());
              res->addHeader("Cache-Control", "no-store");
              r->send(res);
            },
            nullptr,
            [](AsyncWebServerRequest* r, uint8_t* data, size_t len, size_t index, size_t) {
              accumulateJsonBody(r, data, len, index, kMcpMaxBody);
            });
}

}  // namespace nimbus::net
