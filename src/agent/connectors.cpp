#include "connectors.h"
#include "store.h"
#include "store_config.h"                   // harnessConfigFromStore (head resolution)
#include "agent_config.h"
#include "memory_subsystem.h"                // memory::registry(), memory::Lock
#include "orchestrator.h"                    // orchestrator::inScheduledTurn()
#include "provider_verify.h"                 // workspaceProbePending() (CUM-537)
#include "connector_discovery_dev.h"          // engine 2: a key change empties the discovered registry (E2-C1)
#include "../sys/agent_log.h"
#include "../sys/net_util.h"
#include "../sys/tls_arbiter.h"
#include "../sys/psram_static.h"   // the large OAuth handoff buffers live in PSRAM
#include "fs_atomic.h"              // writeFileAtomic, flashMounted: the last good workspace answer
#include "files_subsystem.h"         // files::available - the file routes need an SD card
#include "pdf_tool.h"                // the device PDF writer (one of the PDF routes)
#include "adapters/tavily.h"         // tavily::available - the head's own web.search
#include "transport_tls.h"           // deviceProviderDeps: the provider's own web search

#include <LittleFS.h>

#include "nimbus/orch/connectors_wire.h"     // portable attach builders + catalog
#include "nimbus/orch/mcp_client.h"          // portable JSON-RPC + Streamable HTTP framing
#include "nimbus/orch/mcp_resilience.h"      // portable circuit breaker + retry policy
#include "nimbus/orch/token_refusals.h"      // which service refused its token (E2-CURB)
#include "nimbus/orch/tool_registry.h"       // ToolRegistry (outbound tool registration)
#include "nimbus/harness/turn_memory.h"      // PsramFirstScope

#include <WiFi.h>          // WiFi.status() - the OAuth pump waits for a link
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "nimbus/orch/mcp_oauth.h"           // portable OAuth 2.1 decision layer
#include "nimbus/orch/token_cache.h"
#include "nimbus/orch/oauth_step_runner.h"   // network steps run off the watched loop
#include "../sys/heap_watch.h"               // spawnGate, Scope - the step worker
#include "nimbus/store/persist.h"            // kStorageFullMessage - a refresh token that did not store
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "app_log_store.h"            // E2-ASK1: what a server says of its tools
#include "tools_plain_connectors.h"   // E2-P-CONN1: engine 2 binds the registration
#endif
#include "../sys/task_reaper.h"   // endThisTask: a worker ends without deleting itself (E2-M1)
#include <esp_system.h>   // esp_random - retry jitter source
#include <algorithm>
#include <cstring>        // strcmp - non-allocating state compare in the OAuth callback
#include <memory>
#include <new>       // std::nothrow - alloc failure degrades, never panics
#include <vector>

namespace agent {
namespace connectors {

int list(Info out[], int maxN) {
  String blob = store::connectorsJson();
  if (blob.length() == 0) return 0;
  JsonDocument d;
  if (deserializeJson(d, blob)) return 0;   // malformed blob: no connectors
  int n = 0;
  for (JsonObjectConst c : d.as<JsonArrayConst>()) {
    if (n >= maxN) {
      // Never truncate in SILENCE (prism 2026-08-09): the byte-capped blob can
      // hold ~60 minimal entries, so hitting maxN means real connectors just
      // vanished from the caller's view - the exact N=8 bug, recreated at N=24
      // - while /api/connectors (which parses the blob directly) still shows
      // them. Loud log so the divergence is observable.
      alogf("connectors: list() capped at %d - %d blob entr%s DROPPED",
            maxN, (int)d.as<JsonArrayConst>().size() - n,
            (int)d.as<JsonArrayConst>().size() - n == 1 ? "y" : "ies");
      break;
    }
    Info& i = out[n];
    i = Info{};
    i.name        = (const char*)(c["name"] | "");
    i.prov        = (const char*)(c["prov"] | "any");
    i.kind        = (const char*)(c["kind"] | "mcp");
    i.url         = (const char*)(c["url"]  | "");
    i.connectorId = (const char*)(c["cid"]  | "");
    i.type        = (const char*)(c["type"] | "");
    i.tok         = (const char*)(c["tok"]  | "");
    i.enabled     = nimbus::orch::connectorOn(c["en"]);
    if (!c["oauth"].isNull()) {
      i.hasOauth      = true;
      i.oauthUrl      = (const char*)(c["oauth"]["rurl"] | "");
      i.oauthClientId = (const char*)(c["oauth"]["cid"]  | "");
      i.oauthSecret   = (const char*)(c["oauth"]["sec"]  | "");
      i.oauthRefresh  = (const char*)(c["oauth"]["rtok"] | "");
    }
    if (i.name.length()) n++;               // nameless entries are skipped
  }
  return n;
}

// ---- T3: OAuth refresh broker ------------------------------------------------
// Lane E2-CURB: which service refused the token it was asked with, as its answer's status said. What is compared is what the
// owner stored (the token, or what his sign-in left), so a new one is not refused before it was tried. Any task.
static nimbus::orch::TokenRefusals s_refusals;
static std::string storedCredential(const std::string& name) {
  std::unique_ptr<Info[]> cs(new (std::nothrow) Info[kMaxConnectors]);
  const int n = cs ? list(cs.get(), kMaxConnectors) : 0;
  for (int i = 0; i < n; i++)
    if (cs[i].name == name.c_str()) return (cs[i].tok.length() ? cs[i].tok : cs[i].oauthRefresh).c_str();
  return std::string();
}
static bool tokenRefused(const nimbus::orch::ConnectorInfo& c) {
  return s_refusals.any() && s_refusals.refused(c, c.nameTaken ? std::string() : storedCredential(c.name));
}
static void noteAnswer(const String& name, const String& url, int status, bool opening) {
  if (status > 0) s_refusals.answered(name.c_str(), url.c_str(), storedCredential(name.c_str()), status, opening);
}

// RAM cache of minted access tokens, keyed by connector name and address. Tokens are NEVER
// persisted (NVS holds only the refresh credentials); a reboot just re-mints.
namespace {
static nimbus::orch::TokenCache s_tok;

// W12: per-connector auth OUTCOME (RAM, since boot). The connectors blob holds
// only owner-declared config - enabled was rendered as if it meant working.
// -1 = no live signal yet (static token present, or never attached);
//  1 = an OAuth mint SUCCEEDED this boot (the credential provably works);
//  0 = the last OAuth mint FAILED (bad/expired refresh credential - needs the
//      owner). Keyed like s_tok; small fixed table.
struct AuthState { String name; int8_t st; };
static AuthState s_auth[8];
void noteAuth(const String& name, int8_t st) {
  int slot = 0;
  for (int i = 0; i < 8; i++) {
    if (s_auth[i].name == name) { slot = i; break; }
    if (s_auth[i].name.length() == 0) slot = i;
  }
  s_auth[slot] = {name, st};
}

// The Mistral workspace answer: which Studio connectors the configured key's
// workspace LISTS as active in GET /v1/connectors (plus the is_authenticated hint),
// learned on each Mistral verify. A Studio connector carries no device credential,
// so this is its usability signal; the rule itself (listed + active => usable,
// unprobed => not yet) is the portable nimbus::orch::connectorAuthFor, shared with
// the hosted instance. Written by the verify task, read by the turn task and the
// web handlers, so every access holds s_wsMux (a STATIC mutex: no lazy-create race,
// no heap). A mutex, not a spinlock: readers allocate while matching ids.
static nimbus::orch::MistralWorkspace s_ws;
// Bumped by every reset (a Mistral key change). A probe that started under an older
// generation - its fetch can take ~25 s - must not publish its answer for the new key.
static uint32_t s_wsGen = 0;
static StaticSemaphore_t s_wsMuxBuf;
static SemaphoreHandle_t s_wsMux = xSemaphoreCreateMutexStatic(&s_wsMuxBuf);
struct WsLock {
  WsLock() { xSemaphoreTake(s_wsMux, portMAX_DELAY); }
  ~WsLock() { xSemaphoreGive(s_wsMux); }
  WsLock(const WsLock&) = delete;
  WsLock& operator=(const WsLock&) = delete;
};

// 22 Oct honesty (1): the last good workspace answer lives in a small flash file, so
// a restart or a check that cannot finish never drops a confirmed connector back to
// "not checked" (Lumi, 21 Oct: no check finished on any boot, so the head heard "not
// usable yet" every turn). Loaded once, on the first read after the file area is
// mounted, and only under the key it was learned with (a SHA-256 tag, never the key);
// written only when a fresh answer differs from the last one written.
constexpr char kWsPath[] = "/data/mistral_ws.txt";
constexpr size_t kWsFileMax = 16 * 1024;   // a torn or foreign file is never read whole
static bool s_wsFileLoaded = false;        // guarded by s_wsMux
static std::string s_wsLastDump;           // what the file holds now ("" = unknown)

// Call with s_wsMux held.
void ensureWsLoadedLocked() {
  if (s_wsFileLoaded || s_ws.probed || !flashMounted()) return;
  s_wsFileLoaded = true;
  File f = LittleFS.open(kWsPath, FILE_READ);
  if (!f) return;
  String text;
  if (f.size() <= kWsFileMax) text = f.readString();
  f.close();
  const std::string dump(text.c_str(), text.length());
  const std::string tag = nimbus::orch::mistralKeyTag(store::mistralKey().c_str());
  if (nimbus::orch::loadMistralWorkspace(dump, tag, s_ws)) {
    s_wsLastDump = dump;
    alog("connectors: Mistral workspace answer restored from flash");
  } else {
    alog("connectors: stored Mistral workspace answer ignored (other key or unreadable)");
  }
}

// 22 Oct honesty (2): why the last automatic check did not land ("" = it did, or
// none failed since boot), as a slug the card turns into words, and when.
static char s_wsMiss[12] = "";
static uint32_t s_wsMissMs = 0;
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // engine 1 keeps the slow re-check (engine 2 sweeps instead, lane E2-C1)
// The slow re-check: while an enabled Studio connector is unconfirmed, a fresh check
// is queued every kWorkspaceRecheckMs (the probe queue itself gives up after a few
// quick tries). s_wsRecheckAt is the next one (millis), 0 until the first pump.
static uint32_t s_wsRecheckAt = 0;
#endif

// POST a form-encoded refresh grant to the token URL, parse {access_token,
// expires_in}. One bounded TLS exchange under the work arbiter (same discipline
// as the provider adapters). Returns "" on any failure (attach proceeds unauth'd
// and the provider's 401 shows up in /api/log - never a crash path).
String refreshAccess(const Info& c) {
  int hs = c.oauthUrl.indexOf("://");
  if (hs < 0) return "";
  String rest = c.oauthUrl.substring(hs + 3);
  int slash = rest.indexOf('/');
  String host = slash > 0 ? rest.substring(0, slash) : rest;
  String path = slash > 0 ? rest.substring(slash) : "/";

  String form = String("grant_type=refresh_token")
              + "&refresh_token=" + c.oauthRefresh
              + "&client_id="     + c.oauthClientId;
  if (c.oauthSecret.length()) form += "&client_secret=" + c.oauthSecret;

  arbiter::WorkSlot slot(10000);
  if (!slot) return "";
  WiFiClientSecure client;
  tlsSetup(client);
  client.setHandshakeTimeout(12);
  client.setConnectionTimeout(15000);  // F25: real socket bound (setTimeout is inert here)
  if (!connectHost(client, host.c_str(), 443)) {
    slot.release();
    alogf("connectors: oauth connect %s failed", host.c_str());
    return "";
  }
  String req = String("POST ") + path + " HTTP/1.0\r\n"
             + "Host: " + host + "\r\n"
             + "Content-Type: application/x-www-form-urlencoded\r\n"
             + "Content-Length: " + form.length() + "\r\n"
             + "Connection: close\r\n\r\n";
  client.print(req); client.print(form);

  const uint32_t deadline = millis() + 15000;
  String status;
  while ((int32_t)(millis() - deadline) < 0) {
    if (client.available()) { char ch = client.read(); if (ch == '\n') break; if (ch != '\r') status += ch; }
    else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  String line; bool headersDone = false;
  while (!headersDone && (int32_t)(millis() - deadline) < 0) {
    if (client.available()) {
      char ch = client.read();
      if (ch == '\n') { if (line.length() == 0) headersDone = true; line = ""; }
      else if (ch != '\r') line += ch;
    } else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  JsonDocument doc;
  if (headersDone) deserializeJson(doc, client);
  tlsClose(client);
  slot.release();

  const char* at = doc["access_token"] | "";
  if (!at[0]) {
    alogf("connectors: oauth refresh %s failed (%s)", c.name.c_str(), status.c_str());
    noteAuth(c.name, 0);   // provable sign-in failure - surfaced in the catalog
    return "";
  }
  const long ttl = doc["expires_in"] | 3600;
  s_tok.put(c.name.c_str(), c.url.c_str(), at, ttl, millis());
  alogf("connectors: oauth minted for %s (ttl %lds)", c.name.c_str(), ttl);
  noteAuth(c.name, 1);   // the credential provably works (mint succeeded)
  return at;
}
}  // namespace

int8_t authStateOf(const String& name) {
  for (int i = 0; i < 8; i++)
    if (s_auth[i].name == name) return s_auth[i].st;
  return -1;   // no live signal since boot
}

// The workspace answer's file, written outside the lock (flash I/O); "" writes nothing, and a
// failed write keeps the answer in RAM. Both engines' publish paths share it.
static void writeWsDump(const std::string& dump) {
  if (!dump.empty() && writeFileAtomic(kWsPath, dump, "mistral workspace")) {
    WsLock lk;
    s_wsLastDump = dump;
  }
}

uint32_t mistralProbeGeneration() {
  WsLock lk;
  return s_wsGen;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
bool noteMistralWorkspace(nimbus::orch::MistralWorkspace& fresh, uint32_t generation) {
  // Built OUTSIDE the lock from the discovered registry, then published with a swap, so
  // the lock is held for pointer moves only.
  std::string dump;
  {
    WsLock lk;
    if (generation != s_wsGen) return false;   // the key changed mid-probe: stale answer
    s_ws.listed.swap(fresh.listed);     // a full replace: removed in Mistral => drops out
    s_ws.signedIn.swap(fresh.signedIn);
    s_ws.probed = true;
    s_wsFileLoaded = true;              // the fresh answer outranks any stored one
    s_wsMiss[0] = 0;
    dump = nimbus::orch::dumpMistralWorkspace(
        s_ws, nimbus::orch::mistralKeyTag(store::mistralKey().c_str()));
    if (dump == s_wsLastDump) dump.clear();   // unchanged: no flash write
  }
  writeWsDump(dump);
  return true;
}
#else
bool noteMistralConnectorsProbe(const char* v1ConnectorsBody, uint32_t generation) {
  // Parse OUTSIDE the lock into a scratch answer, then publish with a swap, so the
  // lock is held for pointer moves only (never across the parse).
  nimbus::orch::MistralWorkspace fresh;
  if (!nimbus::orch::noteMistralWorkspaceProbe(fresh, v1ConnectorsBody))
    return false;   // unparseable body (HTTP/transient error): keep the last good answer
  std::string dump;
  {
    WsLock lk;
    if (generation != s_wsGen) return false;   // the key changed mid-probe: stale answer
    s_ws.listed.swap(fresh.listed);     // a full replace: removed in Mistral => drops out
    s_ws.signedIn.swap(fresh.signedIn);
    s_ws.probed = true;
    s_wsFileLoaded = true;              // the fresh answer outranks any stored one
    s_wsMiss[0] = 0;
    dump = nimbus::orch::dumpMistralWorkspace(
        s_ws, nimbus::orch::mistralKeyTag(store::mistralKey().c_str()));
    if (dump == s_wsLastDump) dump.clear();   // unchanged: no flash write
  }
  writeWsDump(dump);
  return true;
}
#endif

void noteWorkspaceCheckMiss(const char* why) {
  const char* slug = "noanswer";
  if (!strcmp(why, "a turn is running")) slug = "busy";
  else if (!strcmp(why, "tls busy")) slug = "network";
  else if (!strcmp(why, "low memory") || strstr(why, "worker")) slug = "memory";
  WsLock lk;
  strlcpy(s_wsMiss, slug, sizeof(s_wsMiss));
  s_wsMissMs = millis();
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
void pumpWorkspaceRecheck() {
  const uint32_t now = millis();
  if (!s_wsRecheckAt) { s_wsRecheckAt = now + nimbus::orch::kWorkspaceRecheckMs; return; }
  if ((int32_t)(now - s_wsRecheckAt) < 0) return;
  s_wsRecheckAt = now + nimbus::orch::kWorkspaceRecheckMs;
  if (provider_verify::workspaceProbePending()) return;   // one is queued or running already
  provider_verify::queueWorkspaceProbeIfStale(0);          // no key / nothing unconfirmed: no-op
}
#endif

// W12: the honest per-connector credential state, one place so the model catalog,
// the wire-side capability scope, and GET /api/connectors all agree. The rule is
// the portable connectorAuthFor (shared with the hosted instance); the device only
// supplies its live inputs: the OAuth mint outcome and the workspace answer.
int8_t connectorAuthState(const nimbus::orch::ConnectorInfo& c) {
  if (c.kind != "builtin" && tokenRefused(c)) return 0;
  const int8_t oauth = c.hasOauth ? authStateOf(c.name.c_str()) : (int8_t)-1;
  WsLock lk;
  ensureWsLoadedLocked();
  return nimbus::orch::connectorAuthFor(c, s_ws, oauth);
}

void resetMistralConnectorsProbe() {
  // Drop the workspace answer so a Studio connector reverts to "not checked yet"
  // (auth=2) until the next verify re-probes. Called on a Mistral key change so a
  // connector listed under the OLD key's workspace can never read usable under a new
  // key before the fresh probe lands.
  {
    WsLock lk;
    s_ws = nimbus::orch::MistralWorkspace();
    s_wsGen++;
    s_wsFileLoaded = true;   // the stored answer belongs to the old key: never load it
    s_wsLastDump.clear();
    s_wsMiss[0] = 0;
  }
  if (flashMounted()) LittleFS.remove(kWsPath);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  discovery::onKeyChanged();   // the discovered connectors were the old key's too (E2-C1)
#endif
}

bool wantsMistralWorkspaceProbe() {
  String blob = store::connectorsJson();
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(blob.c_str(), cs, kMaxConnectors);
  return nimbus::orch::wantsMistralWorkspaceProbe(cs);
}

bool mistralWorkspaceStale() {
  String blob = store::connectorsJson();
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(blob.c_str(), cs, kMaxConnectors);
  WsLock lk;
  ensureWsLoadedLocked();
  return nimbus::orch::mistralWorkspaceStale(cs, s_ws);
}

const char* studioCardState(const nimbus::orch::ConnectorInfo& c, bool probePending) {
  WsLock lk;
  ensureWsLoadedLocked();
  return nimbus::orch::studioCardState(c, s_ws, probePending);
}

std::string providerForName(const std::string& name) {
  String blob = store::connectorsJson();
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(blob.c_str(), cs, kMaxConnectors);
  return nimbus::orch::connectorProviderForName(cs, name);
}

String bearerFor(const Info& c) {
  if (c.tok.length()) return c.tok;          // T2 static token
  if (!c.hasOauth || !c.oauthUrl.length() || !c.oauthRefresh.length()) return "";
  const std::string had = s_tok.get(c.name.c_str(), c.url.c_str(), millis());   // T3: cached mint still fresh?
  return had.empty() ? refreshAccess(c) : String(had.c_str());
}

// ---- portable-layer glue ------------------------------------------------------
// Parse the NVS blob into the portable ConnectorInfo vector (no secrets - the
// bearer is resolved separately via the closure below).
namespace {
std::vector<nimbus::orch::ConnectorInfo> portableList() {
  // The blob parse (non-secret fields + no-silent-drop cap accounting) lives in
  // the portable, host-tested nimbus::orch::parseConnectorsJson - the single
  // parser that locks the Info[8]-vs-kMaxConnectors regression. Secrets (the
  // static token, the OAuth broker fields) are resolved separately by
  // bearerClosure(), so the catalog/attach path never carries them.
  String blob = store::connectorsJson();
  std::vector<nimbus::orch::ConnectorInfo> out;
  int total = 0;
  const int n = nimbus::orch::parseConnectorsJson(blob.c_str(), out, kMaxConnectors, &total);
  if (total > n) {
    // Never truncate in SILENCE (the exact N=8 bug, guarded at N=24): the
    // byte-capped blob can hold far more minimal entries than kMaxConnectors, so
    // hitting the cap means real connectors vanished from the catalog + attach
    // while /api/connectors (which parses the blob directly) still shows them.
    alogf("connectors: portableList capped at %d - %d blob entr%s DROPPED",
          kMaxConnectors, total - n, (total - n) == 1 ? "y" : "ies");
  }
  for (nimbus::orch::ConnectorInfo& c : out) c.refused = tokenRefused(c);
  // W12: honest per-connector credential state for the catalog. Built-ins
  // authenticate provider-side (no device credential); a remote MCP / first-
  // party connector NEEDS one - enabled-with-no-credential is skipped at attach,
  // so the model must not treat it as usable; a Mistral Studio connector reads the
  // workspace answer (auth + the is_authenticated hint the catalog notes). The
  // OAuth mint outcome is device RAM state (authStateOf), applied on top of the
  // portable presence flags by the shared rule.
  {
    WsLock lk;
    ensureWsLoadedLocked();
    nimbus::orch::applyConnectorAuth(out, s_ws, [](const nimbus::orch::ConnectorInfo& c) {
      return authStateOf(c.name.c_str());
    });
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-ASK2: a provider gets a tool server with the names of its reading tools alone, and none at all before the device has
  // its list. An app in which only the owner writes is the device's whole: there its answers count as his own words.
  for (nimbus::orch::ConnectorInfo& c : out) {
    if (!nimbus::orch::deviceAsks(c)) continue;
    c.tools = nimbus::orch::ConnectorInfo::Tools::NotHeld;
    if (c.ownOnly || applog::reading(nimbus::orch::mcp::slugifyServer(c.name).c_str(), c.readers)) c.tools = nimbus::orch::ConnectorInfo::Tools::Held;
    if (c.ownOnly) c.readers.clear();
  }
#endif
  // Abilities "Code sandbox" is the ONLY control for the hosted
  // code_interpreter (wf_plan 3): any stored card is dropped and the toggle adds
  // the openai + mistral built-ins (portable, host-tested applyCodeSandbox).
  nimbus::orch::applyCodeSandbox(out, store::codeSandbox());
  return out;
}

// Bearer closure: re-parse the matching blob entry (for the tok/OAuth secrets the
// portable ConnectorInfo deliberately omits) and mint/return its bearer.
//
// ⚠ prism (2026-08-09): this was the MISSED fourth Info[8] site - and the
// kMaxConnectors fix elsewhere made it a live bug rather than dead code:
// portableList() now surfaces connector #9+, the wire attaches it, this closure
// re-listed only the first 8, found no name match, returned "" - and the
// connector went out UNAUTHENTICATED (provider 401) on exactly the entries the
// fix un-hid. Heap-allocated like the other three sites (tg_poll stack), and
// nothrow so an exhausted heap degrades to "no bearer" instead of a panic.
nimbus::orch::BearerFn bearerClosure() {
  return [](const nimbus::orch::ConnectorInfo& pc) -> std::string {
    std::unique_ptr<Info[]> cs(new (std::nothrow) Info[kMaxConnectors]);
    if (!cs) return std::string();
    const int n = list(cs.get(), kMaxConnectors);
    for (int i = 0; i < n; i++) {
      if (cs[i].name == pc.name.c_str())   // the list may have been saved since `pc` was read: its token is for the address it stands with
        return cs[i].url == pc.url.c_str() ? std::string(bearerFor(cs[i]).c_str()) : std::string();
    }
    return std::string();
  };
}

// The head the turn engine will actually run on, by the SAME rule and the same
// device inputs the engine resolves it with (harnessConfigFromStore: every slug's
// key incl. cumulo/zai/custom, then the router fallback) via the shared
// nimbus::orch::resolveHeadHost. The raw first token named an unkeyed provider
// "YOU are here" whenever the priority list led with one, and a BYOK-only rule would
// name mistral while a cumulo-first device really runs on cumulo.
// The config table (~25 std::function slots) goes on the HEAP, never this task's
// stack (the turn path's stack is the tight one - see kMaxConnectors); C++17
// guaranteed elision builds it in place. No memory: the old raw first token.
std::string currentHost() {
  std::unique_ptr<agent::HarnessConfig> hc(
      new (std::nothrow) agent::HarnessConfig(agent::harnessConfigFromStore()));
  if (!hc) {
    const std::string pri = store::providerPriority().c_str();
    return pri.substr(0, pri.find(','));
  }
  const auto& p = hc->provider;
  return nimbus::orch::resolveHeadHost(p.orchHost ? p.orchHost() : std::string(),
                                       p.providerPriority ? p.providerPriority() : std::string(),
                                       p.hasKey,
                                       p.routerFallbackHost ? p.routerFallbackHost() : std::string());
}
}  // namespace

// ---- attach -------------------------------------------------------------------

void attachOpenAI(JsonDocument& d) {
  nimbus::orch::attachOpenAIWire(d, portableList(), bearerClosure());
}

void attachMistral(JsonDocument& d) {
  nimbus::orch::attachMistralWire(d, portableList());
}

void attachAnthropic(JsonDocument& agentBody) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-CON1: read for a helper at every start, to see a change. A server with a sign-in is left off a helper
  // (anthropic.cpp fitMcpServers), so only whether there is one matters: no token is minted for it.
  const nimbus::orch::BearerFn bearer = [](const nimbus::orch::ConnectorInfo& c) {
    return std::string(c.hasToken || c.hasOauth ? "-" : "");
  };
  nimbus::orch::attachAnthropicWire(agentBody, portableList(), bearer);
#else
  nimbus::orch::attachAnthropicWire(agentBody, portableList(), bearerClosure());
#endif
}

std::vector<nimbus::orch::ConnectorInfo> attachList() { return portableList(); }

std::string attachBearer(const nimbus::orch::ConnectorInfo& c) { return bearerClosure()(c); }

// ---- catalog ------------------------------------------------------------------

// The keys, what holds each provider off for sub-agents (the Spawn seam: CUM-821, so the
// PDF route, the Tools status line and a file task's provider skip a paused one), and the
// file-route inputs every surface shares: an SD card keeps the file, the device has
// provider-file capture, and its own PDF writer.
static nimbus::orch::ProviderState routeState() {
  nimbus::orch::ProviderState ps;
  ps.openaiKeyed    = store::hasOpenaiKey();
  ps.anthropicKeyed = store::hasAnthropicKey();
  ps.mistralKeyed   = store::hasMistralKey();
  ps.openaiPause    = orchestrator::providerPause("openai", nimbus::orch::PaidSeam::Spawn);
  ps.anthropicPause = orchestrator::providerPause("anthropic", nimbus::orch::PaidSeam::Spawn);
  ps.mistralPause   = orchestrator::providerPause("mistral", nimbus::orch::PaidSeam::Spawn);
  ps.fileStoreReady = files::available();
  ps.fileCapture    = true;
  ps.pdfWriter      = pdf_tool::available();
  return ps;
}

nimbus::orch::PdfRoute pdfRoute() {
  return nimbus::orch::pdfRoute(portableList(), routeState());
}

std::vector<std::string> notSetUp() {
  std::vector<std::string> out;
  for (const nimbus::orch::ConnectorSetup& s : nimbus::orch::connectorSetups(portableList(), routeState()))
    out.push_back(s.id);
  return out;
}

String catalog(bool headCallsTools) {
  nimbus::orch::ProviderState ps = routeState();   // keys, pauses + the file-route inputs
  ps.openaiVerified    = store::verifyResult("openai");
  ps.anthropicVerified = store::verifyResult("anthropic");
  ps.mistralVerified   = store::verifyResult("mistral");
  ps.capProbe       = (int8_t)store::capProbe();   // W3b: off => no verified claims
  ps.currentHost    = currentHost();
  // Lane CONN: the head MODEL decides whether a mistral head can run connectors at
  // all (mistral-large-4-0 refuses them), so the catalog must know it.
  ps.headModel      = std::string(store::orchModel(ps.currentHost.c_str()).c_str());
  ps.hostPause      = orchestrator::providerPause(ps.currentHost, nimbus::orch::PaidSeam::Chat);
  ps.mistralProbePending = provider_verify::workspaceProbePending();   // CUM-537
  // CUM-822: the head's own web.search is a route only for a head that can call tools.
  ps.webSearchTool  = headCallsTools && ((tavily::available() && !store::providerOverBudget("tavily")) ||
                                         providers::hostedWebSearchAvailable(deviceProviderDeps()));
  std::string out = nimbus::orch::catalogText(portableList(), ps).c_str();
  // N4: reconcile + discover device-dialed MCP servers on the turn path (WiFi is
  // up here), then append their live status so the model plans around them.
  mcp::sync(memory::registry());
  out += mcp::catalogSection();
  return out.c_str();
}

String knownCatalog() {
  return nimbus::orch::knownCatalogJson().c_str();
}

// Removes every Code Interpreter card from `arr`; `wasOn` is set when one was enabled.
static bool stripCodeInterpreterCards(JsonArray arr, bool& wasOn) {
  bool removed = false;
  for (size_t i = arr.size(); i-- > 0;) {
    JsonObjectConst c = arr[i];
    const char* ty = c["type"] | "";
    const char* nm = c["name"] | "";
    if (strcmp(ty[0] ? ty : nm, "code_interpreter") != 0 && strcmp(nm, "code_interpreter") != 0)
      continue;
    wasOn = wasOn || nimbus::orch::connectorOn(c["en"]);
    arr.remove(i);
    removed = true;
  }
  return removed;
}

bool migrateCodeInterpreterCards() {
  String blob = store::connectorsJson();
  if (!blob.length() || blob.indexOf("code_interpreter") < 0) return false;   // nothing to do
  JsonDocument d;
  if (deserializeJson(d, blob) || !d.is<JsonArray>()) return false;
  bool wasOn = false;
  if (!stripCodeInterpreterCards(d.as<JsonArray>(), wasOn)) return false;
  // An enabled card meant "give me a sandbox": carry that into the one switch FIRST,
  // so a switch that cannot be stored keeps the card (the next boot retries) rather
  // than losing the sandbox the owner had.
  if (wasOn && !store::codeSandbox() && !store::setCodeSandbox(true)) {
    alog("connectors: Code Interpreter card kept: the Code sandbox switch did not store (retried next boot)");
    return false;
  }
  String out;
  serializeJson(d, out);
  // A smaller blob: the shrink-safe write lands even on a full store. Should it not,
  // the stored card is still dropped at every attach (applyCodeSandbox) and this
  // runs again next boot.
  if (!store::setConnectorsJson(out)) {
    alog("connectors: Code Interpreter card migration did not store (retried next boot)");
    return false;
  }
  // Mistral pins tools at conversation creation; a reset that does not store only
  // keeps the old conversation (and its tools) until it resets on its own.
  (void)store::setOrchConvId("");
  alogf("connectors: Code Interpreter card removed (the Code sandbox switch is %s)",
        store::codeSandbox() ? "on" : "off");
  return true;
}

void webStatusInto(JsonObject out) {
  const uint32_t now = millis();
  {
    WsLock lk;
    if (s_wsMiss[0]) {
      out["wsMiss"] = (const char*)s_wsMiss;
      out["wsMissAgeS"] = (now - s_wsMissMs) / 1000;
    }
  }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
  if (store::hasMistralKey() && mistralWorkspaceStale() && s_wsRecheckAt) {
    const int32_t remainMs = (int32_t)(s_wsRecheckAt - now);
    out["wsRecheckS"] = remainMs > 0 ? remainMs / 1000 : 0;
  }
#endif
  out["mistralTools"] = nimbus::orch::mistralWireToolCount(portableList());
  out["mistralToolsAdvised"] = nimbus::orch::kMistralToolsAdvised;
}

const char* pdfRouteSlug() { return pdfRoute().slug; }

// ---- outbound MCP client (N4) ------------------------------------------------

namespace mcp {

// Forward declaration (defined after the anonymous namespace) so the discovery
// closures registered below can reference the proxy handler.
nimbus::orch::ToolResult callTool(const std::string& slug, const std::string& toolName,
                                  ArduinoJson::JsonObjectConst args,
                                  const nimbus::orch::Principal& who, bool* sent);

namespace {

namespace mc = nimbus::orch::mcp;
using nimbus::orch::Principal;
using nimbus::orch::ToolRegistry;
using nimbus::orch::ToolResult;

constexpr int      kMaxToolsPerSrv = 48;       // registry budget guard per server
constexpr int      kMaxPages       = 6;        // tools/list pagination bound
// Response body cap (PSRAM-backed). Sized from a LIVE capture: the real Linear
// MCP tools/list is ~75 KB (53 tools with rich schemas) and arrives in ONE page,
// so a smaller cap (an earlier 48 KB) would TooLarge a real server on discovery.
// 160 KB clears that with headroom while staying well under the transport's
// 256 KB ceiling; PSRAM holds it, and discovery is Lock-free so the parse time
// is bounded only by the discovery timeout.
constexpr size_t   kMaxBodyBytes   = 160 * 1024;
constexpr uint32_t kDiscoverTimeout = 8000;    // per-request budget during discovery
// A tools/call runs on the turn task only, under no card lock: the LAN /mcp endpoint, on the web task the 8 s
// watchdog watches, refuses every mcp.* tool, also through `more` (test_mcp_alias, test_web_guard). So the watchdog
// sets no limit here (lane E2-ASK1, item 226: 20 s would be allowed). A longer call costs the person's wait and
// holds the one TLS work slot (sys/tls_arbiter.h) meanwhile. kCallTimeout is the time in which the answer must be
// here; it does not cut short a connect or a handshake that already runs (exchange()). Twenty seconds since E2-ASK2: with
// four, a slow app's finished work was told as "no answer came".
constexpr uint32_t kCallTimeout    = 20000;    // per tools/call I/O deadline
constexpr uint32_t kConnectTimeout = 4000;     // of it at most, for a server that is not there
constexpr uint32_t kCallAcquire    = 2000;     // max wait for the TLS work slot on a call

// Per-server runtime state, made when its server is first seen: as many as the owner can have connectors, so none of them is
// left out (E2-ASK2: the seventh server was, and nobody was told).
// ⚠ EVERY access to s_srv (sync, catalogSection via catalog(), callTool) MUST hold
// agent::memory::Lock, so that no two tasks ever race on these String members. The
// network itself always runs OUTSIDE the Lock.
struct ServerState {
  String   slug;
  String   name;
  String   url;               // the URL we discovered against (re-discover on change)
  bool     discovered = false;
  bool     given = false;     // Desired::given as its tools were registered
  int8_t   lastErr = -1;      // last mc::ErrorKind on failure (-1 = none), for the catalog
  int      toolCount = 0;
  String   sessionId;         // Mcp-Session-Id for a stateful server ("" if stateless)
  mc::CircuitBreaker breaker;
  uint32_t askedMs = 0;       // when it was last asked for its tools, 0: never (mc::nextListToAsk)
};
ServerState* s_srv[kMaxConnectors];

// Caller MUST hold agent::memory::Lock (see the s_srv note above).
ServerState* slotFor(const String& slug, bool create) {
  ServerState** room = nullptr;
  for (ServerState*& s : s_srv) {
    if (s && s->slug == slug) return s;
    if (!s && !room) room = &s;
  }
  if (!create || !room) return nullptr;   // no room: another list of servers is coming in just now; the next turn has it
  *room = new (std::nothrow) ServerState();
  if (*room) (*room)->slug = slug;
  return *room;
}

// ---- URL parse ---------------------------------------------------------------
struct UrlParts { bool ok = false; bool tls = true; String host; uint16_t port = 443; String path; };

UrlParts parseUrl(const String& url) {
  UrlParts u;
  int sep = url.indexOf("://");
  if (sep < 0) return u;
  String scheme = url.substring(0, sep);
  scheme.toLowerCase();
  if (scheme == "https")      { u.tls = true;  u.port = 443; }
  else if (scheme == "http")  { u.tls = false; u.port = 80; }
  else return u;
  String rest = url.substring(sep + 3);
  int slash = rest.indexOf('/');
  String hostport = slash >= 0 ? rest.substring(0, slash) : rest;
  u.path = slash >= 0 ? rest.substring(slash) : "/";
  int colon = hostport.indexOf(':');
  if (colon >= 0) {
    u.host = hostport.substring(0, colon);
    long p = hostport.substring(colon + 1).toInt();
    if (p <= 0 || p > 65535) return u;
    u.port = (uint16_t)p;
  } else {
    u.host = hostport;
  }
  if (u.host.length() == 0) return u;
  u.ok = true;
  return u;
}

// ---- low-level HTTP read helpers --------------------------------------------
// Read one CRLF-terminated line (without the CRLF) before the deadline. Returns
// false if the socket closes with no more data before a full line arrives.
bool readLine(Client& c, uint32_t deadline, String& line) {
  line = "";
  while ((int32_t)(millis() - deadline) < 0) {
    if (c.available()) {
      char ch = (char)c.read();
      if (ch == '\n') return true;
      if (ch != '\r') line += ch;
    } else if (!c.connected() && !c.available()) {
      return line.length() > 0;  // last unterminated line
    } else {
      delay(2);
    }
  }
  return false;  // timed out
}

// Read exactly n bytes (or until close) into out, respecting the deadline and the
// body cap. Returns false only on a hard timeout with nothing pending.
bool readN(Client& c, uint32_t deadline, size_t n, std::string& out, bool& tooLarge) {
  while (out.size() < n && (int32_t)(millis() - deadline) < 0) {
    if (c.available()) {
      char ch = (char)c.read();
      if (out.size() >= kMaxBodyBytes) { tooLarge = true; return true; }
      out += ch;
    } else if (!c.connected() && !c.available()) {
      return true;  // server closed early
    } else {
      delay(2);
    }
  }
  return out.size() >= n || (int32_t)(millis() - deadline) < 0;
}

// Read to end-of-connection (Connection: close / no length), capped.
void readToClose(Client& c, uint32_t deadline, std::string& out, bool& tooLarge) {
  while ((int32_t)(millis() - deadline) < 0) {
    if (c.available()) {
      char ch = (char)c.read();
      if (out.size() >= kMaxBodyBytes) { tooLarge = true; return; }
      out += ch;
    } else if (!c.connected() && !c.available()) {
      return;
    } else {
      delay(2);
    }
  }
}

// De-chunk a Transfer-Encoding: chunked body off the socket, capped.
void readChunked(Client& c, uint32_t deadline, std::string& out, bool& tooLarge) {
  while ((int32_t)(millis() - deadline) < 0) {
    String sizeLine;
    if (!readLine(c, deadline, sizeLine)) return;
    if (sizeLine.length() == 0) continue;             // tolerate stray CRLF
    long sz = strtol(sizeLine.c_str(), nullptr, 16);  // hex chunk size
    if (sz <= 0) return;                              // 0 => last chunk (or parse fail)
    for (long i = 0; i < sz && (int32_t)(millis() - deadline) < 0;) {
      if (c.available()) {
        char ch = (char)c.read();
        if (out.size() >= kMaxBodyBytes) { tooLarge = true; return; }
        out += ch;
        i++;
      } else if (!c.connected() && !c.available()) {
        return;
      } else {
        delay(2);
      }
    }
    String crlf;
    readLine(c, deadline, crlf);  // consume the CRLF after the chunk
  }
}

// A request/response for one Streamable HTTP exchange, bundled so the transport
// helpers stay under the argument + complexity budget.
struct McpReq {
  UrlParts    u;
  String      bearer;
  String      session;      // Mcp-Session-Id to echo (empty = none)
  std::string body;
  uint32_t    timeoutMs = 8000;
  uint32_t    connectMs = 0;    // of it for the connect (0 = all of it)
  uint32_t    acquireMs  = 0;   // max wait for the work slot (0 = use timeoutMs).
                                // The call path sets this small, so that a busy
                                // slot is told to the person soon.
};
struct McpResp {
  int           status = 0;             // HTTP status (0 = transport failure)
  std::string   body;
  std::string   ctype;                  // Content-Type
  String        session;                // Mcp-Session-Id from the response
  mc::ErrorKind kind = mc::ErrorKind::None;
  bool          sent = false;           // the request went out (its answer may still be missing)
};

// Open the socket (TLS or plain) with a short connect-retry, bounded by deadline. Both
// clients come by their real types so the TLS dial carries the host for SNI (lane SNI: a
// Client& here reached the overload that dialed TLS by address with no name).
bool mcpConnect(WiFiClientSecure& tls, WiFiClient& plain, const UrlParts& u, uint32_t deadline) {
  for (int attempt = 0; attempt < 3 && (int32_t)(millis() - deadline) < 0; attempt++) {
    const int ok = u.tls ? connectHost(tls, u.host.c_str(), u.port) : connectHost(plain, u.host.c_str(), u.port);
    if (ok) return true;
    delay(400);
  }
  return false;
}

// Send the POST request line, headers, and body. Accept BOTH response shapes so
// a server may answer with a JSON body or a streamed (SSE) one.
void mcpSend(Client& c, const McpReq& q) {
  String req = String("POST ") + q.u.path + " HTTP/1.1\r\n"
             + "Host: " + q.u.host + "\r\n"
             + "Content-Type: application/json\r\n"
             + "Accept: application/json, text/event-stream\r\n"
             + "MCP-Protocol-Version: " + mc::kProtocolVersion + "\r\n";
  if (q.bearer.length())  req += "Authorization: Bearer " + q.bearer + "\r\n";
  if (q.session.length()) req += "Mcp-Session-Id: " + q.session + "\r\n";
  req += "Content-Length: " + String((unsigned)q.body.size()) + "\r\n"
       + "Connection: close\r\n\r\n";
  c.print(req);
  if (!q.body.empty()) c.write((const uint8_t*)q.body.data(), q.body.size());
}

// Read the status line + headers. Returns the HTTP status (0 on timeout before a
// status line); sets r.ctype/r.session and the body-framing out-params.
int mcpReadHead(Client& c, uint32_t deadline, McpResp& r, bool& chunked, long& contentLen) {
  chunked = false;
  contentLen = -1;
  String statusLine;
  if (!readLine(c, deadline, statusLine)) return 0;
  int sp = statusLine.indexOf(' ');
  int status = sp >= 0 ? statusLine.substring(sp + 1, sp + 4).toInt() : 0;
  String h;
  while (readLine(c, deadline, h) && h.length() > 0) {
    int colon = h.indexOf(':');
    if (colon < 0) continue;
    String key = h.substring(0, colon); key.trim(); key.toLowerCase();
    String val = h.substring(colon + 1); val.trim();
    if (key == "content-type") r.ctype = val.c_str();
    else if (key == "mcp-session-id") r.session = val;
    else if (key == "transfer-encoding") { val.toLowerCase(); if (val.indexOf("chunked") >= 0) chunked = true; }
    else if (key == "content-length") contentLen = val.toInt();
  }
  return status;
}

// One Streamable HTTP request/response under the work arbiter. Fills `r`; on a
// transport failure r.status == 0 and r.kind says why. Bounded by q.timeoutMs.
void exchange(const McpReq& q, McpResp& r) {
  r = McpResp{};
  arbiter::WorkSlot slot(q.acquireMs ? q.acquireMs : q.timeoutMs);
  if (!slot) {
    r.kind = mc::ErrorKind::Timeout;
    return;
  }
  WiFiClientSecure tls;
  WiFiClient plain;
  Client* c;
  if (q.u.tls) {
    tlsSetup(tls);
    tls.setHandshakeTimeout(12);
    tls.setConnectionTimeout(q.connectMs ? q.connectMs : q.timeoutMs);
    c = &tls;
  } else {
    plain.setTimeout(q.timeoutMs / 1000 ? q.timeoutMs / 1000 : 1);
    c = &plain;
  }
  const uint32_t deadline = millis() + q.timeoutMs;
  if (!mcpConnect(tls, plain, q.u, q.connectMs ? millis() + q.connectMs : deadline)) {
    c->stop(); slot.release();
    r.kind = mc::ErrorKind::Connect;
    return;
  }
  mcpSend(*c, q);
  r.sent = true;
  bool chunked;
  long clen;
  r.status = mcpReadHead(*c, deadline, r, chunked, clen);
  if (r.status == 0) {
    c->stop(); slot.release();
    r.kind = mc::ErrorKind::Timeout;
    return;
  }
  bool tooLarge = false;
  if (chunked)        readChunked(*c, deadline, r.body, tooLarge);
  else if (clen >= 0) readN(*c, deadline, (size_t)clen, r.body, tooLarge);
  else                readToClose(*c, deadline, r.body, tooLarge);
  c->stop();
  slot.release();
  if (tooLarge) r.kind = mc::ErrorKind::TooLarge;
}

// Is this entry a server the device asks? Engine 1: one it dials, approved. Engine 2 (lane E2-ASK2): and one the owner gave to an
// AI provider, for its tool list and for the calls that change something (orch::deviceAsks).
bool asksIt(const nimbus::orch::ConnectorInfo& c) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return nimbus::orch::deviceAsks(c);
#else
  return c.kind == "mcp" && c.enabled && c.deviceDialed && c.approved && !c.url.empty();
#endif
}

// Resolve a device-dialed server's live URL + bearer by slug, FAIL-CLOSED on the
// same predicate as desiredServers (kind=mcp, enabled, device-dialed, approved,
// has url). This is the dial-time gate, so a revoked (appr:0) or non-device
// server whose stale tool is still registered, or a same-slug provider-only MCP,
// is never dialed. The dev/appr flags come from the portable parser (list()/Info
// does not carry them); the secret bearer comes from the secret-carrying list().
bool resolveServer(const String& slug, String& urlOut, String& bearerOut, String& nameOut) {
  std::vector<nimbus::orch::ConnectorInfo> pcs;
  nimbus::orch::parseConnectorsJson(store::connectorsJson().c_str(), pcs, kMaxConnectors, nullptr);
  String name;
  bool tokenless = false;   // the token of that name is an entry's that stands before it (ConnectorInfo::nameTaken)
  for (const auto& c : pcs) {
    if (!asksIt(c)) continue;
    if (mc::slugifyServer(c.name) != std::string(slug.c_str())) continue;
    name = c.name.c_str();
    urlOut = c.url.c_str();
    tokenless = c.nameTaken;
    break;
  }
  if (name.length() == 0) return false;   // not an approved, device-dialed server
  nameOut = name;
  if (tokenless) return true;
  std::unique_ptr<Info[]> cs(new (std::nothrow) Info[kMaxConnectors]);
  if (!cs) return false;
  const int n = list(cs.get(), kMaxConnectors);
  for (int i = 0; i < n; i++)
    if (cs[i].name == name) {
      if (cs[i].url != urlOut) return false;   // saved since with another address
      bearerOut = bearerFor(cs[i]);
      break;
    }
  return true;
}

// The desired set entry for reconcile: a device-dialed, approved, enabled MCP
// server with a URL. Read from the portable list (carries dev/appr flags).
struct Desired { String slug; String name; String url; bool given = false; };   // given: an AI provider runs its reading tools
std::vector<Desired> desiredServers() {
  std::vector<Desired> out;
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(store::connectorsJson().c_str(), cs, kMaxConnectors, nullptr);
  for (const auto& c : cs) {
    if (!asksIt(c)) continue;
    Desired d;
    d.slug = mc::slugifyServer(c.name).c_str();
    d.name = c.name.c_str();
    d.url  = c.url.c_str();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    d.given = !c.deviceDialed && !c.ownOnly;
#endif
    out.push_back(std::move(d));
  }
  return out;
}

// The registry name prefix owning one server's tools.
std::string prefixOf(const String& slug) { return std::string("mcp.") + slug.c_str() + "."; }

// Retry-with-jitter wrapper around exchange() for the (Lock-free) discovery path.
void exchangeRetry(const McpReq& q, int maxAttempts, McpResp& r) {
  mc::RetryConfig rc;
  for (int attempt = 0; attempt < maxAttempts; attempt++) {
    exchange(q, r);
    if (r.status >= 200 && r.status < 300 && r.kind == mc::ErrorKind::None) return;  // parser judges content
    // Retryable: a transport failure (status 0), any 5xx (exchange leaves kind
    // None for HTTP responses, so check the status directly), or a transient kind.
    bool retryable = (r.status == 0) ? true
                   : (r.status >= 500 && r.status < 600) ? true
                   : mc::isRetryable(r.kind, r.status);
    if (!retryable || attempt + 1 >= maxAttempts) return;
    delay(mc::retryDelayMs(rc, attempt, esp_random()));
  }
}

// Collect one tools/list page into `tools`; returns the ToolsListResult so the
// caller can read ok/nextCursor.
mc::ToolsListResult collectToolsPage(const McpReq& base, const String& session,
                                     const String& serverName, const String& cursor,
                                     std::vector<mc::ToolDef>& tools) {
  McpReq lq = base;
  lq.session = session;
  lq.body = mc::buildToolsList(std::string(cursor.c_str()));
  McpResp r;
  exchangeRetry(lq, 2, r);
  // A capped/absent body is authoritative over a parse of its truncated prefix.
  if (mc::isTransportError(r.kind)) {
    mc::ToolsListResult lr;
    lr.error = r.kind;
    lr.errorMsg = mc::nextStepError(r.kind, serverName.c_str());
    return lr;
  }
  mc::ToolsListResult lr = mc::parseToolsList(r.status, r.ctype, r.body, serverName.c_str());
  if (!lr.ok) return lr;
  // Per-server tool budget, deterministic (first kMaxToolsPerSrv survive). The
  // helper returns the exact drop count so a truncated toolset is logged, never
  // silent (AGENTS.md no-silent-drop discipline).
  size_t dropped = mc::appendToolsWithinBudget(tools, lr.tools, (size_t)kMaxToolsPerSrv);
  if (dropped)
    alogf("mcp: %s exposed >%d tools - %u dropped", serverName.c_str(), kMaxToolsPerSrv, (unsigned)dropped);
  return lr;
}

// initialize -> initialized. What the server says of itself lands in `ir`, its session's id ("" for one without) in `session`.
bool openSession(const McpReq& base, const std::string& serverName, int attempts, mc::InitializeResult& ir, String& session, mc::ErrorKind& kindOut) {
  McpReq q = base;
  q.session = "";
  q.body = mc::buildInitialize("nimbus", "");
  McpResp r;
  exchangeRetry(q, attempts, r);
  if (mc::isTransportError(r.kind)) { kindOut = r.kind; return false; }  // capped/absent body
  ir = mc::parseInitialize(r.status, r.ctype, r.body, serverName);
  if (!ir.ok) { kindOut = ir.error; return false; }
  session = r.session;
  q.session = session;
  q.body = mc::buildInitializedNotification();   // best-effort; no response expected
  exchange(q, r);
  return true;
}

// Discover one server: initialize -> initialized -> tools/list (paged). Pure
// NETWORK, touching NO shared s_srv state (so it runs entirely OUTSIDE the memory
// Lock): tool defs land in `tools`, any session id in `sessionOut`. Returns false
// on any transport/RPC failure.
bool discover(const String& serverName, const UrlParts& u, const String& bearer,
              std::vector<mc::ToolDef>& tools, String& sessionOut, mc::ErrorKind& kindOut) {
  McpReq base;
  base.u = u;
  base.bearer = bearer;
  base.timeoutMs = kDiscoverTimeout;
  mc::InitializeResult ir;
  if (!openSession(base, serverName.c_str(), 2, ir, sessionOut, kindOut)) return false;
  if (!ir.hasTools) { kindOut = mc::ErrorKind::None; return true; }  // no tools is valid
  String cursor = "";
  for (int page = 0; page < kMaxPages; page++) {
    mc::ToolsListResult lr = collectToolsPage(base, sessionOut, serverName, cursor, tools);
    if (!lr.ok) { kindOut = lr.error; return false; }
    if (lr.nextCursor.empty() || (int)tools.size() >= kMaxToolsPerSrv) break;
    cursor = lr.nextCursor.c_str();
  }
  kindOut = mc::ErrorKind::None;
  return true;
}

// The server's tools as they register: a tool with no description of its own reads "<slug> tool".
std::vector<mc::ToolDef> described(const String& slug, const std::vector<mc::ToolDef>& tools) {
  std::vector<mc::ToolDef> out = tools;
  for (auto& t : out)
    if (t.description.empty()) t.description = std::string(slug.c_str()) + " tool";
  return out;
}

// A tool the provider runs: it only reads, by the list the owner approved too (AppLog::listRead).
bool readsOnly(const String& slug, const mc::ToolDef& t) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return t.mark == mc::ToolMark::Reads && agent::applog::mark(slug.c_str(), t.name.c_str()) == 'r';
#else
  return t.mark == mc::ToolMark::Reads;
#endif
}

// Register a discovered server's tools into the registry. CALLER MUST HOLD
// agent::memory::Lock (this is an in-RAM mutation of the shared registry, which
// the AsyncTCP /mcp reader also touches under that Lock).
void registerToolsLocked(ToolRegistry& reg, const Desired& srv, const std::vector<mc::ToolDef>& all) {
  const String& slug = srv.slug;
  reg.removeByPrefix(prefixOf(slug));   // clear any stale set before re-adding
  std::vector<mc::ToolDef> tools = all;
  if (srv.given)   // lane E2-ASK2: what only reads the provider runs; here stands what changes something
    tools.erase(std::remove_if(tools.begin(), tools.end(), [&](const mc::ToolDef& t) { return readsOnly(slug, t); }), tools.end());
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: no old-engine tool registers on engine 2 (RB-I0)
  mc::registerServerTools(reg, std::string(slug.c_str()), described(slug, tools),
                          [](const std::string& s, const std::string& tn, ArduinoJson::JsonObjectConst a,
                             const Principal& who) { return callTool(s, tn, a, who); });
#else
  agent::tools::connectorsdev::addServer(reg, std::string(slug.c_str()), described(slug, tools));   // E2-P-CONN1
#endif
}

}  // namespace

static constexpr const char* kNotAutomated = "External tools are turned off during automated turns.";

// Pre-flight for a remote tool call, factored out to keep callTool under the
// complexity budget: RBAC (write access), the automated-turn gate, FAIL-CLOSED
// server resolution (only an enabled, device-dialed, APPROVED entry resolves), and
// the URL parse. Returns "" on success - filling url/bearer/name/u - else a
// ready-to-surface, house-style error line.
static std::string callToolPreflight(const std::string& slug, const Principal& who,
                                     String& url, String& bearer, String& name, UrlParts& u) {
  // RBAC: a remote tool can have side effects; require an approved account with
  // write access. Unknown/revoked (no perms) and Guest are refused, fail-closed.
  if (!who.perms().writeOwn)
    return "This tool needs an approved account with write access.";
  // An unattended turn (a routine firing, a fan-out synthesis chewing on untrusted
  // sub-agent text) must never reach an external server.
  if (agent::orchestrator::inScheduledTurn())
    return kNotAutomated;
  // resolveServer is FAIL-CLOSED: false unless the slug is an enabled, device-
  // dialed, APPROVED mcp entry - so a revoked server whose stale tool is still
  // registered, or a same-slug provider-only MCP, is never dialed.
  if (!resolveServer(String(slug.c_str()), url, bearer, name))
    return mc::nextStepError(mc::ErrorKind::Connect, slug, "server not configured or not approved");
  u = parseUrl(url);
  if (!u.ok)
    return "MCP server " + std::string(name.c_str()) + " has an invalid URL. Fix it on the device web page.";
  return "";
}

// The server ended the session the call carried (it was restarted): it took nothing. A new session into `q`, for the one more time.
__attribute__((noinline)) static bool openAnew(McpReq& q, const std::string& name) {
  mc::InitializeResult ir;
  mc::ErrorKind kind;
  return openSession(q, name, 1, ir, q.session, kind);
}

// What the model reads of a call that was made.
ToolResult told(const mc::CallToolResult& r) {
  if (r.ok && !r.isError) return ToolResult::ok(r.text);
  ToolResult failed = ToolResult::fail(!r.ok ? r.errorMsg : r.text.empty() ? "the tool reported an error" : r.text);
  failed.unsure = r.unsure;
  return failed;
}

// The call itself: did it go out (`sent`)? If an answer came is known when it was read (callTool).
static void carryCall(McpReq& q, const std::string& name, McpResp& resp, bool* sent) {
  exchange(q, resp);
  if (mc::sessionGone(resp.status, q.session.length() > 0) && openAnew(q, name)) exchange(q, resp);
  if (sent) *sent = resp.sent && !mc::refusedUnread(resp.status);
}

// The handler body for a discovered tool: proxy the call out to its server.
// Runs on the turn task outside the dispatcher's card lock (nimbus/sys/web_guard.h:
// a tool server's connect and handshake can take seconds), bounded by a short timeout
// and the per-server breaker (like web.search); the LAN /mcp endpoint refuses it.
ToolResult callTool(const std::string& slug, const std::string& toolName,
                    ArduinoJson::JsonObjectConst args, const Principal& who, bool* sent, bool* answered) {
  String url, bearer, name;
  UrlParts u;
  std::string pre = callToolPreflight(slug, who, url, bearer, name, u);
  if (!pre.empty()) return ToolResult::fail(pre);
  const std::string nameS = name.c_str();

  // The shared s_srv slot (see the s_srv note) is read and written under the lock
  // sync() uses, never held across the request: no task holds the card lock across a
  // network request.
  String session;
  {
    agent::memory::Lock lk;
    ServerState* st = slotFor(String(slug.c_str()), true);
    const uint32_t now = millis();
    if (st && !st->breaker.allow(now)) {
      uint32_t left = st->breaker.cooldownRemaining(now) / 1000;
      return ToolResult::fail(mc::coolingDownError(nameS, left));
    }
    if (st) session = st->sessionId;
  }

  std::string argsJson;
  serializeJson(args, argsJson);
  // Single attempt on the hot path, with a bounded work-slot wait + I/O deadline; the
  // breaker handles a server that keeps failing.
  McpReq q;
  q.u = u;
  q.bearer = bearer;
  q.session = session;
  q.body = mc::buildToolsCall(toolName, argsJson);
  q.timeoutMs = kCallTimeout;
  q.connectMs = kConnectTimeout;
  q.acquireMs = kCallAcquire;
  McpResp resp;
  carryCall(q, nameS, resp, sent);
  noteAnswer(name, url, resp.status, /*opening=*/false);
  // The outcome back into the slot (it may have been retracted meanwhile: then dropped).
  auto settle = [&](bool ok) {
    agent::memory::Lock lk;
    ServerState* st = slotFor(String(slug.c_str()), false);
    if (!st) return;
    st->sessionId = resp.session.length() ? resp.session : q.session;
    if (ok) st->breaker.onSuccess();
    else st->breaker.onFailure(millis());
  };
  // What came of it, the transport's own verdict before a parse of half a body; a call that went out and was not answered may
  // have run, and says so (lane E2-SIGN1).
  const mc::CallToolResult r = mc::callOutcome(resp.sent, resp.kind, resp.status, resp.ctype, resp.body, nameS);
  if (answered) *answered = resp.sent && !r.unsure;
  settle(r.ok);
  return told(r);
}

// The tools and the state of every server nobody wants any more go. The card lock is held.
static void retractOthers(ToolRegistry& reg, const std::vector<Desired>& want) {
  for (ServerState*& st : s_srv) {
    if (!st) continue;
    bool keep = false;
    for (const auto& d : want)
      if (d.slug == st->slug && d.url == st->url) { keep = true; break; }
    if (keep) continue;
    reg.removeByPrefix(prefixOf(st->slug));
    delete st;
    st = nullptr;
  }
}

// Whose list may be read now (all false: any server's that waits).
struct Ask {
  bool first = false;                  // only one that was never asked
  const std::string* tool = nullptr;   // only one whose tool this may be, and not again right away (mc::listAskedInCall)
  bool pressed = false;                // ... but for a button of the owner's
};

// Phase 1 (LOCK, in-RAM only): retract tools for servers no longer wanted, then
// pick at most ONE not-yet-discovered server to dial: one never asked first, then the
// one asked longest ago, so a server that is down does not keep the others unread
// (mc::nextListToAsk, lane E2-ASK1). Returns true + fills `pick`.
bool reconcileAndPick(ToolRegistry& reg, const std::vector<Desired>& want, const Ask& ask, Desired& pick) {
  agent::memory::Lock lk;
  retractOthers(reg, want);
  const uint32_t now = millis();
  std::vector<mc::ListAsk> asks(want.size());
  for (size_t i = 0; i < want.size(); i++) {
    const Desired& d = want[i];
    ServerState* st = slotFor(d.slug, true);
    if (!st) {
      alogf("mcp: no memory for %s, next turn", d.name.c_str());
      continue;
    }
    st->name = d.name;
    st->url = d.url;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-ASK1: approved anew since its list was read, between two messages: it is read anew, as the one that approval was given to.
    st->discovered = st->discovered && agent::applog::known(d.slug.c_str()) && st->given == d.given;   // (E2-ASK2: other tools stand here then)
    st->given = d.given;
    // E2-CURH: a request names the tools of a list not read yet as they were when it was read last; a call of one reads it (reach).
    const agent::PsramFirstScope psram;   // up to some hundred names
    if (!st->discovered) reg.setUnread(d.slug.c_str(), agent::applog::named(d.slug.c_str(), d.given));
#endif
    asks[i] = {!st->discovered && st->breaker.cooldownRemaining(now) == 0, st->askedMs};   // cooling down: a later turn
    if (ask.tool) asks[i].waits = mc::namesToolOf(d.slug.c_str(), *ask.tool) && mc::listAskedInCall(asks[i], now, ask.pressed);
  }
  const int at = mc::nextListToAsk(asks, now);
  if (at < 0 || (ask.first && asks[at].askedMs)) return false;
  pick = want[at];
  ServerState* st = slotFor(pick.slug, false);   // there: it was asked about just above, under this lock
  (void)st->breaker.allow(now);                  // clears: its cooldown is over
  st->askedMs = mc::askedAt(now);
  return true;
}

// The result of a phase-2 network discovery, handed to phase 3.
struct DiscoveryOutcome {
  bool                     urlOk = false;  // the picked URL parsed
  bool                     ok = false;     // discovery succeeded
  std::vector<mc::ToolDef> tools;
  String                   session;
  mc::ErrorKind            kind = mc::ErrorKind::None;
};

// Phase 3 (LOCK, in-RAM only): commit the discovery outcome to the slot + registry.
void commitDiscovery(ToolRegistry& reg, const Desired& pick, const DiscoveryOutcome& o) {
  agent::memory::Lock lk;
  ServerState* st = slotFor(pick.slug, true);
  if (!st) return;   // table filled up between phases (config churn); next turn retries
  if (!o.ok) {
    st->breaker.onFailure(millis());
    st->askedMs = mc::askedAt(millis());   // it rests from now on, however long it hung (mc::listAskedInCall)
    st->lastErr = (int8_t)(o.urlOk ? o.kind : mc::ErrorKind::Malformed);
    alogf("mcp: discover %s failed (%d)", pick.name.c_str(), (int)st->lastErr);
    return;
  }
  registerToolsLocked(reg, pick, o.tools);
  st->discovered = true;
  st->toolCount = (int)o.tools.size();
  st->sessionId = o.session;
  st->breaker.onSuccess();
  st->lastErr = -1;
  alogf("mcp: %s ready (%d tools)", pick.name.c_str(), st->toolCount);
}

// Phases 2 and 3 for the picked server.
static void readList(ToolRegistry& reg, const Desired& pick) {
  // phase 2 (LOCK-FREE): the network handshake for the picked server.
  UrlParts u = parseUrl(pick.url);
  String url2, bearer, name2;
  DiscoveryOutcome o;
  o.urlOk = u.ok;
  bool okCfg = u.ok && resolveServer(pick.slug, url2, bearer, name2);
  o.ok = okCfg && discover(pick.name, u, bearer, o.tools, o.session, o.kind);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (o.ok) agent::applog::listRead(pick.slug.c_str(), o.tools);   // E2-ASK1: under no lock (a checksum of it all)
#endif
  if (okCfg) noteAnswer(pick.name, pick.url, o.ok ? 200 : o.kind == mc::ErrorKind::Unauthorized ? 401 : 0, /*opening=*/true);
  commitDiscovery(reg, pick, o);                   // phase 3 (Lock)
}

static mc::ListPace s_pace;   // the poll task only

void sync(ToolRegistry& reg, bool first) {
  if (first && (WiFi.status() != WL_CONNECTED || !s_pace.due(millis()))) return;
  s_pace.looks(millis());
  const std::vector<Desired> want = desiredServers();   // blob parse only, no s_srv - Lock-free
  Desired pick;
  Ask ask;
  ask.first = first;
  const bool one = reconcileAndPick(reg, want, ask, pick);   // phase 1 (Lock)
  s_pace.found(one);
  if (one) readList(reg, pick);
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
uint32_t msToNextList() { return s_pace.msToNext(millis()); }

// Why no tool of the server `tool` names can be called now, as callTool says it; "": its list is read, or no server has that name.
static std::string unreadWhy(const std::vector<Desired>& want, const std::string& tool) {
  agent::memory::Lock lk;
  for (const Desired& d : want) {
    if (!mc::namesToolOf(d.slug.c_str(), tool)) continue;
    const ServerState* st = slotFor(d.slug, false);
    if (st && st->discovered) continue;
    return mc::listUnreadError(st && st->lastErr > 0 ? (mc::ErrorKind)st->lastErr : mc::ErrorKind::Connect, d.name.c_str(),
                               st ? st->breaker.cooldownRemaining(millis()) : 0);
  }
  return "";
}

std::string reach(ToolRegistry& reg, const std::string& tool, bool pressed) {
  const std::vector<Desired> want = desiredServers();
  Desired pick;
  Ask ask;
  ask.tool = &tool, ask.pressed = pressed;
  if (agent::orchestrator::inScheduledTurn()) return unreadWhy(want, tool).empty() ? "" : kNotAutomated;   // it reaches no server (callToolPreflight)
  if (reconcileAndPick(reg, want, ask, pick)) readList(reg, pick);
  return unreadWhy(want, tool);
}
#endif

// Names of device-dialed servers that are enabled but NOT approved (pending).
std::vector<std::string> pendingServers() {
  std::vector<std::string> pending;
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(store::connectorsJson().c_str(), cs, kMaxConnectors, nullptr);
  for (const auto& c : cs)
    if (c.kind == "mcp" && c.enabled && c.deviceDialed && !c.approved && !c.url.empty())
      pending.push_back(c.name);
  return pending;
}

std::string catalogSection() {
  std::vector<Desired> want = desiredServers();
  const std::vector<std::string> pending = pendingServers();
  if (want.empty() && pending.empty()) return "";

  std::string out = "\n[DEVICE MCP SERVERS]\n"
                    "These remote MCP servers are dialed by the device directly; their tools "
                    "appear as mcp.<server>.<tool> and you can call them like any tool.\n";
  const uint32_t now = millis();
  {
    agent::memory::Lock lk;   // reads the shared s_srv table (see its note)
    for (const auto& d : want) {
      ServerState* st = slotFor(d.slug, false);
      out += "- " + std::string(d.name.c_str()) + ": ";
      if (st && st->discovered) {
        out += std::to_string(st->toolCount) + " tool(s) ready (mcp." + std::string(d.slug.c_str()) + ".*)";
      } else if (st && st->breaker.state() != mc::BreakerState::Closed) {
        out += "unreachable, cooling down (" + std::to_string(st->breaker.cooldownRemaining(now) / 1000) + "s)";
      } else {
        out += "connecting on the next turn";
      }
      out += "\n";
    }
  }
  for (const auto& p : pending)
    out += "- " + std::string(p.c_str()) +
           ": configured but NOT yet approved - the owner must approve it before its tools can be used.\n";
  return out;
}

// ---- OAuth 2.1 acquisition driver (CUM-256) ----------------------------------
// See connectors.h. All the pure decisions are in nimbus::orch::mcp::oauth (host-
// tested); this driver does the bounded TLS I/O under the shared work arbiter and
// the NVS blob write. It is a single-flight state machine advanced ONE network
// step per pump() on the main loop - never a new task, never a second TLS slot.
namespace oauth {

namespace {
namespace oa = nimbus::orch::mcp::oauth;

// A general (non-MCP) bounded HTTP request over the work arbiter, reusing the
// same socket/read helpers as exchange(). OAuth documents are small; the shared
// body cap (kMaxBodyBytes) is far more than enough.
struct HttpResp {
  int           status = 0;
  std::string   body;
  std::string   ctype;
  mc::ErrorKind kind = mc::ErrorKind::None;
};

// One general HTTP request over the arbiter. Bundled so the call stays under the
// argument-count gate; contentType is only emitted when there is a body.
struct HttpReq {
  const char* method = "GET";
  UrlParts    u;
  const char* contentType = "application/json";
  std::string body;
  uint32_t    timeoutMs = 8000;
};

void httpDo(const HttpReq& q, HttpResp& r) {
  const UrlParts& u = q.u;
  r = HttpResp{};
  if (!u.ok) { r.kind = mc::ErrorKind::Connect; return; }
  arbiter::WorkSlot slot(q.timeoutMs);
  if (!slot) { r.kind = mc::ErrorKind::Timeout; return; }
  WiFiClientSecure tls;
  WiFiClient plain;
  Client* c;
  if (u.tls) {
    tlsSetup(tls);
    tls.setHandshakeTimeout(12);
    tls.setConnectionTimeout(q.timeoutMs);
    c = &tls;
  } else {
    plain.setTimeout(q.timeoutMs / 1000 ? q.timeoutMs / 1000 : 1);
    c = &plain;
  }
  const uint32_t deadline = millis() + q.timeoutMs;
  if (!mcpConnect(tls, plain, u, deadline)) {
    c->stop(); slot.release();
    r.kind = mc::ErrorKind::Connect;
    return;
  }
  String req = String(q.method) + " " + u.path + " HTTP/1.1\r\n"
             + "Host: " + u.host + "\r\n"
             + "Accept: application/json\r\n";
  if (!q.body.empty())
    req += String("Content-Type: ") + q.contentType + "\r\n"
         + "Content-Length: " + String((unsigned)q.body.size()) + "\r\n";
  req += "Connection: close\r\n\r\n";
  c->print(req);
  if (!q.body.empty()) c->write((const uint8_t*)q.body.data(), q.body.size());
  McpResp head;  // only for the header reader's out-params
  bool chunked;
  long clen;
  r.status = mcpReadHead(*c, deadline, head, chunked, clen);
  r.ctype = head.ctype;
  if (r.status == 0) {
    c->stop(); slot.release();
    r.kind = mc::ErrorKind::Timeout;
    return;
  }
  bool tooLarge = false;
  if (chunked)        readChunked(*c, deadline, r.body, tooLarge);
  else if (clen >= 0) readN(*c, deadline, (size_t)clen, r.body, tooLarge);
  else                readToClose(*c, deadline, r.body, tooLarge);
  c->stop();
  slot.release();
  if (tooLarge) r.kind = mc::ErrorKind::TooLarge;
}

// An OAuth endpoint must be a PUBLIC https URL. Requiring https protects the
// tokens in flight; requiring a non-private host (reusing the CUM-255 routability
// predicate) stops a malicious/compromised MCP server from steering the device's
// discovery + token requests at an internal address (SSRF). OAuth sign-in is for
// hosted servers; a LAN server should use a static token instead (see docs/mcp.md).
bool publicHttps(const String& url) {
  UrlParts u = parseUrl(url);
  return u.ok && u.tls && nimbus::orch::urlRoutableToProviderHead(std::string(url.c_str()));
}

// scheme://host[:port] origin of a parsed URL (default ports omitted).
String originOf(const UrlParts& u) {
  String o = (u.tls ? "https://" : "http://") + u.host;
  const bool defaultPort = (u.tls && u.port == 443) || (!u.tls && u.port == 80);
  if (!defaultPort) o += ":" + String(u.port);
  return o;
}

// A hex token of `bytes` bytes from the device RNG (for state + the cosmetic
// user code). Never a secret - the PKCE verifier is separate and never displayed.
String randHex(int bytes) {
  static const char* h = "0123456789abcdef";
  String s;
  for (int i = 0; i < bytes; i++) {
    uint8_t b = (uint8_t)(esp_random() & 0xFF);
    s += h[b >> 4];
    s += h[b & 0xf];
  }
  return s;
}

// The single-flight flow. The main-loop pump owns it between steps; while a step
// worker runs (s_runner.busy()) the worker owns it and the pump leaves it alone.
enum class Phase : uint8_t { Idle, DiscoverPR, DiscoverAS, Register, ShowConsent, HaveCode, Done, Failed };
struct Flow {
  bool     active = false;
  Phase    phase = Phase::Idle;
  String   connName;
  String   resourceUrl;     // the MCP server URL (RFC 8707 resource)
  String   issuer;
  String   authorizeEndpoint, tokenEndpoint, registrationEndpoint;
  String   scope;
  String   clientId, clientSecret;
  String   verifier, challenge, state, userCode;
  // Per-flow launch key (CUM-274): minted at the authenticated flow start, revealed
  // ONLY to the owner (the auth-gated status verify URL + web-UI QR), and REQUIRED on
  // the otherwise-ungated /oauth/go redirect. Without it a LAN peer cannot obtain the
  // state-bearing authorize URL, so cannot leak `state` and bind their own account.
  String   launchKey;
  String   redirectUri, authorizeUrl, code;
  String   error;
  uint32_t nextStepMs = 0;
};
Flow s_flow;  // main-loop-owned, lent to the step worker while it runs
nimbus::orch::OauthStepRunner s_runner;   // starts each network step off the loop

// Cross-task handoff (AsyncTCP web task <-> main-loop pump), fixed buffers only so
// the critical section never allocates. Strings live only in s_flow / snapshot.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool s_reqStart = false, s_reqCode = false, s_reqCancel = false;
// The large buffers live in PSRAM (psram_static.h); only the 4-byte references stay
// in internal RAM. The lock (s_mux) stays internal.
char s_inName[64] = {0}, s_inState[64] = {0};
char (&s_inRedirect)[128] = ::nimbus::psramStatic<char[128]>();
char (&s_inCode)[1024]    = ::nimbus::psramStatic<char[1024]>();
// snapshot published for the web/screen (read on the web task).
volatile bool s_snapActive = false;
char s_snapPhase[16] = {0}, s_snapConn[64] = {0}, s_snapUserCode[16] = {0};
char (&s_snapVerify)[160]   = ::nimbus::psramStatic<char[160]>();    // PSRAM
char (&s_snapErr)[192]      = ::nimbus::psramStatic<char[192]>();    // PSRAM
char (&s_snapAuthUrl)[1024] = ::nimbus::psramStatic<char[1024]>();   // PSRAM
// The state expected on the callback while awaiting consent, published so the
// (unauthenticated) /oauth/cb handler can DROP a non-matching callback before it
// touches the single handoff slot - a LAN peer cannot then clobber the real code
// with wrong-state spam. Empty unless a flow is awaiting consent. Not a secret and
// never returned by statusJson.
char s_snapState[64] = {0};
// The per-flow launch key required to read the authorize URL via /oauth/go (CUM-274).
// Published only while awaiting consent (empty otherwise). It reaches the owner only
// through the auth-gated verify URL / web QR, never through an unauthenticated path,
// and is compared by authorizeUrl() before any state-bearing URL is returned.
char s_snapLaunchKey[64] = {0};

void setBuf(char* dst, size_t cap, const char* src) {
  size_t n = 0;
  if (src)
    for (; n + 1 < cap && src[n]; n++) dst[n] = src[n];
  dst[n] = '\0';
}

const char* phaseName(Phase p) {
  switch (p) {
    case Phase::Idle:        return "idle";
    case Phase::DiscoverPR:  return "discovering";
    case Phase::DiscoverAS:  return "discovering";
    case Phase::Register:    return "registering";
    case Phase::ShowConsent: return "awaiting-consent";
    case Phase::HaveCode:    return "finishing";
    case Phase::Done:        return "connected";
    case Phase::Failed:      return "failed";
  }
  return "idle";
}

// Publish s_flow -> the snapshot buffers (called from the pump only).
void publish() {
  String verify = s_flow.redirectUri;  // the short device URL the QR/code points at
  if (verify.endsWith("/oauth/cb")) verify = verify.substring(0, verify.length() - 2) + "go";
  // Carry the per-flow launch key on the verify URL (CUM-274): the owner's QR / link
  // authorizes /oauth/go, while a keyless LAN request to it is turned away.
  if (s_flow.launchKey.length()) verify += "?k=" + s_flow.launchKey;
  portENTER_CRITICAL(&s_mux);
  s_snapActive = s_flow.active;
  setBuf(s_snapPhase, sizeof(s_snapPhase), phaseName(s_flow.phase));
  setBuf(s_snapConn, sizeof(s_snapConn), s_flow.connName.c_str());
  setBuf(s_snapUserCode, sizeof(s_snapUserCode), s_flow.userCode.c_str());
  setBuf(s_snapVerify, sizeof(s_snapVerify),
         (s_flow.phase == Phase::ShowConsent) ? verify.c_str() : "");
  setBuf(s_snapErr, sizeof(s_snapErr), s_flow.error.c_str());
  setBuf(s_snapAuthUrl, sizeof(s_snapAuthUrl),
         (s_flow.phase == Phase::ShowConsent) ? s_flow.authorizeUrl.c_str() : "");
  setBuf(s_snapState, sizeof(s_snapState),
         (s_flow.phase == Phase::ShowConsent) ? s_flow.state.c_str() : "");
  setBuf(s_snapLaunchKey, sizeof(s_snapLaunchKey),
         (s_flow.phase == Phase::ShowConsent) ? s_flow.launchKey.c_str() : "");
  portEXIT_CRITICAL(&s_mux);
}

// `status`: the HTTP status that led here (0 when none), logged so support tells the causes apart (review copyb-07).
void fail(const String& msg, int status = 0) {
  alogf("mcp oauth: %s sign-in failed (status %d): %s", s_flow.connName.c_str(), status, msg.c_str());   // K01..K06
  s_flow.phase = Phase::Failed;
  s_flow.error = msg;
  s_flow.nextStepMs = millis() + 3600000;  // park; a new start/cancel resets it
}

// Find a device-dialed mcp connector by name and set up a fresh flow.
void startFlow(const char* name, const char* redirectBase) {
  s_flow = Flow{};
  s_flow.connName = name;
  std::vector<nimbus::orch::ConnectorInfo> cs;
  nimbus::orch::parseConnectorsJson(store::connectorsJson().c_str(), cs, kMaxConnectors, nullptr);
  for (const auto& c : cs)
    if (c.kind == "mcp" && c.name == std::string(name) && !c.url.empty()) {
      s_flow.resourceUrl = c.url.c_str();
      break;
    }
  if (s_flow.resourceUrl.length() == 0) { s_flow.active = true; fail("Signing in needs the service's web address first."); return; }
  if (!publicHttps(s_flow.resourceUrl)) {
    s_flow.active = true;
    fail("This service can't use sign-in from the device. If it gives you an access token (in its settings), paste "
         "it in the Credential / token box instead.");
    return;
  }
  String base = redirectBase;
  while (base.endsWith("/")) base.remove(base.length() - 1);
  s_flow.redirectUri = base + "/oauth/cb";
  uint8_t rnd[32];
  for (int i = 0; i < 32; i++) rnd[i] = (uint8_t)(esp_random() & 0xFF);
  oa::Pkce pk = oa::makePkce(rnd);
  s_flow.verifier = pk.verifier.c_str();
  s_flow.challenge = pk.challenge.c_str();
  s_flow.state = randHex(16);
  s_flow.launchKey = randHex(16);   // 128-bit /oauth/go capability (CUM-274)
  s_flow.userCode = randHex(3);  // 6 hex chars, cosmetic
  s_flow.userCode.toUpperCase();
  s_flow.active = true;
  s_flow.phase = Phase::DiscoverPR;
  s_flow.nextStepMs = 0;
}

// --- one network step per phase ----------------------------------------------

// Fetch + parse protected-resource metadata from one candidate well-known URL.
// Fills issuer + scope from it on success; returns whether it yielded an issuer.
bool tryProtectedResource(const String& wk) {
  if (!publicHttps(wk)) return false;
  HttpResp r;
  { HttpReq q; q.method = "GET"; q.u = parseUrl(wk); q.timeoutMs = 8000; httpDo(q, r); }
  if (r.status < 200 || r.status >= 300) return false;
  oa::ProtectedResourceMeta m = oa::parseProtectedResourceMetadata(r.body);
  if (!m.ok) return false;
  String issuer = m.authorizationServers[0].c_str();
  if (!publicHttps(issuer)) return false;  // never follow a private/non-https issuer (SSRF)
  s_flow.issuer = issuer;
  s_flow.scope = oa::scopeStringFor(m.scopesSupported).c_str();
  return true;
}

void stepDiscoverPR() {
  UrlParts ru = parseUrl(s_flow.resourceUrl);
  if (!ru.ok) { fail("That web address isn't valid. It should start with https://."); return; }
  const std::string res = std::string(s_flow.resourceUrl.c_str());
  // RFC 9728: try the path-suffixed metadata location first (the canonical spot,
  // where mcp.linear.app advertises it), then the origin-level form. If neither
  // yields an issuer, fall back to the resource's own origin as the issuer (the
  // common same-origin case). All candidates are gated to public https.
  if (!tryProtectedResource(oa::wellKnownProtectedResourcePath(res).c_str()) &&
      !tryProtectedResource(oa::wellKnownProtectedResource(res).c_str())) {
    s_flow.issuer = originOf(ru);  // resource is public https (checked at startFlow)
  }
  s_flow.phase = Phase::DiscoverAS;
  s_flow.nextStepMs = millis() + 300;
}

// The connector sign-in's lines for the person on the Connectors page (lane E2-COPYB; review copyb-07, copyb-08: one
// cause a reference, and the page's own label for the token box).
// Every line reaches the page through s_snapErr / statusJson's err (kSignInErrMax bytes with its end): each must fit
// whole (second read copyb2-01; tools/release_gate/test_connector_fail_fits.py checks the fail() literals too).
constexpr size_t kSignInErrMax = 192;
constexpr char kSignInNotSecure[] =
    "This service's sign-in doesn't meet the device's security rules. Your account is safe. If it gives you an access "
    "token, paste it in the Credential / token box instead. (ref K02)";
constexpr char kSignInUnreachable[] = "Couldn't reach this service's sign-in; a later try may work. (ref K05)";
constexpr char kSignInNotOffered[] =
    "This service doesn't offer signing in from the device. If it gives you an access token (found in the "
    "service's settings), paste it in the Credential / token box instead. (ref K01)";
constexpr char kSignInManual[] =
    "This service doesn't let the device register itself for sign-in. If it gives you an access token (found in "
    "the service's settings), paste it in the Credential / token box instead. (ref K06)";
static_assert(sizeof(s_snapErr) == kSignInErrMax, "the page's error buffer is the size these lines are held to");
static_assert(sizeof(kSignInNotSecure) <= kSignInErrMax, "K02 must fit the page's error buffer");
static_assert(sizeof(kSignInUnreachable) <= kSignInErrMax, "K05 must fit the page's error buffer");
static_assert(sizeof(kSignInNotOffered) <= kSignInErrMax, "K01 must fit the page's error buffer");
static_assert(sizeof(kSignInManual) <= kSignInErrMax, "K06 must fit the page's error buffer");

// K05 is only a service that could not be reached or answered with its own error (5xx); any other answer is final.
bool unreachable(int status) { return status == 0 || status >= 500; }

void stepDiscoverAS() {
  String wk = oa::wellKnownAuthServer(std::string(s_flow.issuer.c_str())).c_str();
  HttpResp r;
  { HttpReq q; q.method = "GET"; q.u = parseUrl(wk); q.timeoutMs = 8000; httpDo(q, r); }
  if (r.status < 200 || r.status >= 300) { fail(unreachable(r.status) ? kSignInUnreachable : kSignInNotOffered, r.status); return; }
  oa::AuthServerMeta m = oa::parseAuthServerMetadata(r.body);
  if (!m.ok) { fail(kSignInNotOffered, r.status); return; }
  if (!oa::supportsS256(m)) { fail(kSignInNotSecure); return; }
  // The authorize + token endpoints come from server-controlled metadata and the
  // device POSTs to the token one: gate both to public https so a malicious server
  // cannot steer the device at an internal address (SSRF).
  if (!publicHttps(String(m.authorizationEndpoint.c_str())) ||
      !publicHttps(String(m.tokenEndpoint.c_str()))) {
    fail(kSignInNotSecure);
    return;
  }
  s_flow.authorizeEndpoint = m.authorizationEndpoint.c_str();
  s_flow.tokenEndpoint = m.tokenEndpoint.c_str();
  // Only accept a registration endpoint that is itself public https.
  s_flow.registrationEndpoint =
      publicHttps(String(m.registrationEndpoint.c_str())) ? String(m.registrationEndpoint.c_str()) : String("");
  if (s_flow.scope.length() == 0) s_flow.scope = oa::scopeStringFor(m.scopesSupported).c_str();
  if (s_flow.registrationEndpoint.length() == 0) {
    fail(kSignInManual);
    return;
  }
  s_flow.phase = Phase::Register;
  s_flow.nextStepMs = millis() + 300;
}

void buildAuthorize() {
  oa::AuthorizeParams ap;
  ap.authorizationEndpoint = s_flow.authorizeEndpoint.c_str();
  ap.clientId = s_flow.clientId.c_str();
  ap.redirectUri = s_flow.redirectUri.c_str();
  ap.codeChallenge = s_flow.challenge.c_str();
  ap.state = s_flow.state.c_str();
  ap.scope = s_flow.scope.c_str();
  ap.resource = s_flow.resourceUrl.c_str();
  s_flow.authorizeUrl = oa::buildAuthorizeUrl(ap).c_str();
}

void stepRegister() {
  oa::RegistrationParams p;
  p.redirectUris = {std::string(s_flow.redirectUri.c_str())};
  if (s_flow.scope.length()) p.scope = s_flow.scope.c_str();
  std::string body = oa::buildRegistrationRequest(p);
  HttpResp r;
  { HttpReq q; q.method = "POST"; q.u = parseUrl(s_flow.registrationEndpoint); q.contentType = "application/json"; q.body = body; q.timeoutMs = 10000; httpDo(q, r); }
  if (r.status < 200 || r.status >= 300) { fail(unreachable(r.status) ? kSignInUnreachable : kSignInManual, r.status); return; }
  oa::RegistrationResult rr = oa::parseRegistrationResponse(r.body);
  if (!rr.ok) { fail(kSignInManual, r.status); return; }
  s_flow.clientId = rr.clientId.c_str();
  s_flow.clientSecret = rr.clientSecret.c_str();
  buildAuthorize();
  s_flow.phase = Phase::ShowConsent;
  s_flow.nextStepMs = millis() + 3600000;  // wait for the owner's callback
}

// Write the minted refresh token into the connector's T3 oauth blob slot, so
// bearerFor()/refreshAccess() mints access tokens from here on. NEVER logged.
// StorageFull: the blob did not land (a full NVS), so the flow fails with the
// storage-full sentence instead of "connected" over a token the next boot never sees.
// Review (verifier's missed item): no room, a list that does not read and a connector removed meanwhile are told apart.
enum class RefreshWrite : uint8_t { Ok, TooBig, Unreadable, Gone, StorageFull };
RefreshWrite writeRefreshToBlob(const oa::TokenResponse& tok) {
  JsonDocument d;
  if (deserializeJson(d, store::connectorsJson()) || !d.is<JsonArray>()) return RefreshWrite::Unreadable;
  for (JsonObject o : d.as<JsonArray>()) {
    if (s_flow.connName != (const char*)(o["name"] | "")) continue;
    if (s_flow.resourceUrl != (const char*)(o["url"] | "")) return RefreshWrite::Gone;   // another service by now
    JsonObject oauth = o["oauth"].to<JsonObject>();
    oauth["rurl"] = s_flow.tokenEndpoint;
    oauth["cid"] = s_flow.clientId;
    oauth["sec"] = s_flow.clientSecret;   // "" for a public client
    oauth["rtok"] = tok.refreshToken.c_str();
    String out;
    serializeJson(d, out);
    if (out.length() > 3500) return RefreshWrite::TooBig;   // blob cap (same as the save endpoint)
    if (!store::setConnectorsJson(out)) return RefreshWrite::StorageFull;
    // Connectors pin at conversation creation: drop the conversation (an erase, so it
    // lands on a full NVS too).
    (void)store::setOrchConvId("");
    return RefreshWrite::Ok;
  }
  return RefreshWrite::Gone;
}

void stepExchange() {
  oa::CodeExchangeParams p;
  p.code = s_flow.code.c_str();
  p.codeVerifier = s_flow.verifier.c_str();
  p.clientId = s_flow.clientId.c_str();
  p.clientSecret = s_flow.clientSecret.c_str();
  p.redirectUri = s_flow.redirectUri.c_str();
  p.resource = s_flow.resourceUrl.c_str();
  std::string body = oa::buildCodeExchangeForm(p);
  HttpResp r;
  { HttpReq q; q.method = "POST"; q.u = parseUrl(s_flow.tokenEndpoint); q.contentType = "application/x-www-form-urlencoded"; q.body = body; q.timeoutMs = 10000; httpDo(q, r); }
  oa::TokenResponse tok = oa::parseTokenResponse(r.body);
  if (!tok.ok) { fail("Sign-in didn't finish. To try again, open the service under Connected apps.", r.status); return; }
  if (tok.refreshToken.empty()) {
    fail("This service only allows short sign-ins, so the device can't stay connected. If it gives you an access token, "
         "paste it in the Credential / token box instead. (ref K03)");
    return;
  }
  const RefreshWrite w = writeRefreshToBlob(tok);
  if (w == RefreshWrite::StorageFull) { fail(nimbus::store::kStorageFullMessage); return; }
  if (w == RefreshWrite::Gone) { fail("That service was removed while you were signing in. To connect it, add it again under Connected apps and sign in."); return; }
  if (w == RefreshWrite::Unreadable) { fail("Signed in, but the device couldn't read its list of services, so the sign-in wasn't kept. To fix it, remove the service and add it again."); return; }
  if (w != RefreshWrite::Ok) { fail("Signed in, but the device has no room for another service. To make room, remove one you no longer use. (ref K04)"); return; }
  s_flow.phase = Phase::Done;
  s_flow.error = "";
  s_flow.nextStepMs = millis() + 3600000;
  alogf("mcp oauth: %s connected (refresh token stored)", s_flow.connName.c_str());
}

}  // namespace

String begin(const String& name, const String& redirectBase) {
  if (name.length() == 0) return "Pick a connector to connect.";
  if (redirectBase.length() == 0) return "The device address is unknown; reload the page and try again.";
  portENTER_CRITICAL(&s_mux);
  setBuf(s_inName, sizeof(s_inName), name.c_str());
  setBuf(s_inRedirect, sizeof(s_inRedirect), redirectBase.c_str());
  s_reqStart = true;
  portEXIT_CRITICAL(&s_mux);
  return "";
}

bool callback(const String& state, const String& code, String& errOut) {
  if (code.length() == 0) { errOut = "The sign-in did not return an authorization code."; return false; }
  // Drop a callback whose state does not match the flow awaiting consent BEFORE it
  // touches the single handoff slot. Without this, an unauthenticated LAN peer could
  // spam /oauth/cb with a wrong state and overwrite the real code mid-race; the
  // pump's own state check would then discard the (now clobbered) real code. The
  // expected state is published only while awaiting consent (empty otherwise).
  const char* sc = state.c_str();  // no allocation inside the critical section
  const char* cc = code.c_str();
  portENTER_CRITICAL(&s_mux);
  // strcmp/setBuf only - never a String op (heap alloc) inside portENTER_CRITICAL.
  const bool match = s_snapState[0] && sc[0] && strcmp(sc, s_snapState) == 0;
  if (match && !s_reqCode) {
    setBuf(s_inState, sizeof(s_inState), sc);
    setBuf(s_inCode, sizeof(s_inCode), cc);
    s_reqCode = true;
  }
  portEXIT_CRITICAL(&s_mux);
  if (!match) { errOut = "This sign-in response did not match a request in progress."; return false; }
  return true;
}

void cancel() {
  portENTER_CRITICAL(&s_mux);
  s_reqCancel = true;
  portEXIT_CRITICAL(&s_mux);
}

String authorizeUrl(const String& launchKey) {
  char buf[1024], key[64];
  portENTER_CRITICAL(&s_mux);
  setBuf(buf, sizeof(buf), s_snapAuthUrl);
  setBuf(key, sizeof(key), s_snapLaunchKey);   // copy out; compare off the critical section
  portEXIT_CRITICAL(&s_mux);
  // CUM-274: only hand back the state-bearing authorize URL to a caller that presents
  // the owner-only launch key. A keyless / wrong-key request (any unauthenticated LAN
  // peer) gets "" and is redirected to the home page, so `state` never leaks.
  if (!oa::launchAuthorized(std::string(key), std::string(launchKey.c_str()))) return String();
  return String(buf);
}

String statusJson() {
  char phase[16], conn[64], userCode[16], verify[160], err[192];
  bool active;
  portENTER_CRITICAL(&s_mux);
  active = s_snapActive;
  setBuf(phase, sizeof(phase), s_snapPhase);
  setBuf(conn, sizeof(conn), s_snapConn);
  setBuf(userCode, sizeof(userCode), s_snapUserCode);
  setBuf(verify, sizeof(verify), s_snapVerify);
  setBuf(err, sizeof(err), s_snapErr);
  portEXIT_CRITICAL(&s_mux);
  JsonDocument d;
  d["active"] = active;
  d["phase"] = phase;
  d["conn"] = conn;
  d["userCode"] = userCode;
  d["verifyUrl"] = verify;
  d["error"] = err;
  String out;
  serializeJson(d, out);
  return out;
}

namespace {
// The steps that talk to the network, run only on the step worker.
bool networkStep(Phase p) {
  return p == Phase::DiscoverPR || p == Phase::DiscoverAS || p == Phase::Register ||
         p == Phase::HaveCode;
}

void runStep() {
  switch (s_flow.phase) {
    case Phase::DiscoverPR: stepDiscoverPR(); break;
    case Phase::DiscoverAS: stepDiscoverAS(); break;
    case Phase::Register:   stepRegister();   break;
    case Phase::HaveCode:   stepExchange();   break;
    default: break;
  }
  publish();
}

// The worker: one step, off the watched main loop, then it deletes itself. Its
// stack is internal RAM (the step reads flash and NVS), gated like the verify's.
constexpr uint32_t kStepStackBytes = 8192;
void stepTask(void*) {
  {
    nimbus::heapwatch::Scope worker(nimbus::heapwatch::kWorker);
    runStep();
  }
  s_runner.done();
  nimbus::sysreap::endThisTask();   // E2-M1: the loop deletes it, never IDLE0 (crash c1efeadf)
}

bool spawnStepWorker() {
  if (nimbus::heapwatch::spawnGate(kStepStackBytes, "oauth") != nimbus::heapwatch::SpawnVerdict::Ok)
    return false;   // a turn in flight or low memory: the runner asks again later
  return xTaskCreate(stepTask, "mcpoauth", kStepStackBytes, nullptr, 1, nullptr) == pdPASS;
}
}  // namespace

void pump() {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
  // This is the connectors subsystem's one main-loop hook, so it also runs the slow
  // Mistral workspace re-check (a timestamp compare on most passes). Engine 1 only.
  pumpWorkspaceRecheck();
#endif
  // A step worker owns the flow: requests wait in their slots until it is done.
  if (s_runner.busy()) return;
  // Drain the cross-task requests first (cheap, always).
  bool doStart, doCode, doCancel;
  char name[64], redir[128], code[600], state[64];
  portENTER_CRITICAL(&s_mux);
  doStart = s_reqStart; doCode = s_reqCode; doCancel = s_reqCancel;
  s_reqStart = s_reqCode = s_reqCancel = false;
  setBuf(name, sizeof(name), s_inName);
  setBuf(redir, sizeof(redir), s_inRedirect);
  setBuf(code, sizeof(code), s_inCode);
  setBuf(state, sizeof(state), s_inState);
  portEXIT_CRITICAL(&s_mux);

  if (doCancel) { s_flow = Flow{}; publish(); return; }
  if (doStart) { startFlow(name, redir); publish(); }
  if (doCode && s_flow.active && s_flow.phase == Phase::ShowConsent &&
      s_flow.state.length() && s_flow.state == String(state)) {
    // Only a callback whose state matches THIS flow advances it. A stray or
    // spoofed callback (wrong/blank state) is ignored, never aborts the flow, so
    // a LAN peer cannot cancel an in-progress consent by hitting /oauth/cb.
    s_flow.code = code;
    s_flow.phase = Phase::HaveCode;
    s_flow.nextStepMs = 0;   // process promptly
  }

  if (!s_flow.active) return;
  if ((int32_t)(millis() - s_flow.nextStepMs) < 0) return;   // throttle
  if (WiFi.status() != WL_CONNECTED) { s_flow.nextStepMs = millis() + 2000; return; }
  // ShowConsent / Done / Failed / Idle: nothing to do. A network step never runs
  // here (the watched loop): the worker runs it (test_oauth_step_runner).
  s_runner.pump(networkStep(s_flow.phase), millis(), spawnStepWorker);
}

}  // namespace oauth

}  // namespace mcp

}  // namespace connectors
}  // namespace agent
