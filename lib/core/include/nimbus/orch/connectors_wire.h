#pragma once
#include <ArduinoJson.h>

#include <cstdint>

#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/head_switch.h"   // HeadPause - what holds a provider off

// connectors_wire - the PORTABLE half of the connectors subsystem (host-tested
// via pio test -e native). It owns the pure decisions: given a parsed connector
// list + provider state, (a) build the per-provider request-body attach JSON and
// (b) render the model-facing catalog text. NO Arduino / store / TLS here - the
// device layer (src/agent/connectors.cpp) parses the NVS blob into ConnectorInfo,
// supplies the bearer closure (static token or OAuth-minted), and calls these.
//
// The three attach seams mirror where each provider actually runs connectors:
//   OpenAI    - Responses `tools[]` on both the head turn AND sub-agent dispatch
//               ({type:mcp, server_url|connector_id, authorization?}).
//   Mistral   - Conversations `tools[]` on the head single-shot turn AND on
//               sub-agent dispatch (mistralDispatch → POST /v1/conversations →
//               attachMistral): built-ins {type:<name>} + Studio-named
//               connectors both attach there. The HEAD TOOL-LOOP does NOT - it
//               runs /v1/chat/completions and forces tool_choice, which 422s
//               with built-in connectors (a documented Mistral limitation, not
//               a bug); the head's own web search on loop turns is the registry
//               `web.search` tool (Tavily), so a keyless Tavily means the head
//               must DELEGATE web work to a mistral sub-agent, which has it.
//   Anthropic - managed-agent creation body `mcp_servers[]` (sub-agents only;
//               the head is one forced tool, so MCP can't run mid-turn).

namespace nimbus {
namespace orch {

// A connector as the model/wire sees it - no secrets. `type` is the stable
// known-catalog id (defaults to `name` when the blob omits it).
struct ConnectorInfo {
  std::string name;         // display + OpenAI server_label / Mistral tool type
  std::string prov;         // "openai" | "anthropic" | "mistral" | "any"
  std::string kind;         // "builtin" | "mcp" | "connector"
  std::string url;          // remote MCP server URL (kind=mcp)
  std::string connectorId;  // OpenAI first-party connector id (kind=connector)
  std::string type;         // known-catalog id (UI/docs join); "" -> use name
  bool enabled = false;
  // W12: credential state (no secrets): -1 = no live signal / not applicable
  // (builtins auth provider-side), 1 = a credential is present and (for OAuth)
  // provably minted this boot, 0 = the last OAuth sign-in FAILED, 2 = a
  // credential is REQUIRED but missing (the attach skips this connector). For a
  // Mistral Studio connector 1/2 come from the workspace probe (see `workspace`).
  int8_t auth = -1;
  // Credential PRESENCE (no secret value): whether the blob entry carries a
  // static token / OAuth broker fields. These are the same has-flags the web GET
  // already exposes, and let the portable parser compute `auth` without the
  // device secret-parse. Set by parseConnectorsJson.
  bool hasToken = false;
  bool hasOauth = false;
  // N4: the DEVICE dials this remote MCP server directly (blob "dev":1 or true), as
  // opposed to only attaching it to a provider's request body. Only meaningful
  // for kind=="mcp".
  bool deviceDialed = false;
  // N4: the owner has APPROVED this server for device-side use (blob "appr":1).
  // Fail-closed: an unapproved device-dialed server is never dialed and its
  // tools are never registered. Set by parseConnectorsJson.
  bool approved = false;
  // What the Mistral workspace probe says about a Mistral Studio connector
  // (prov=mistral, kind=connector); NotApplicable for every other entry. Stamped
  // by applyConnectorAuth together with `auth`. Only Listed* map to auth=1; the
  // SignedIn distinction is an informational hint for the catalog, never a gate.
  enum class Workspace : int8_t {
    NotApplicable = -1,
    Unprobed = 0,           // no workspace answer yet (fail-closed: auth=2)
    NotListed = 1,          // absent from GET /v1/connectors, or listed inactive
    ListedNotSignedIn = 2,  // listed + active, is_authenticated:false (usable)
    ListedSignedIn = 3,     // listed + active, is_authenticated:true (usable)
  };
  Workspace workspace = Workspace::NotApplicable;
  // Lane E2-ASK2, the owner's two ticks on a tool server's card (blob "own":1, "free":["tool"]): only he writes in this app, so
  // reading it brings nothing from outside; and the changing tools of it that run without asking him.
  bool ownOnly = false;
  std::vector<std::string> freeTools;
  static constexpr size_t kMaxFree = 12;
  // What a tool server said of its tools, as the device holds it. An AI provider runs only the ones that read (`readers`, by the
  // server's own word, in its order); what changes something goes through the device. With none of them, or while the device does
  // not hold the list, the server has no place in a provider's request. NotAsked: nobody reads lists here (engine 1, the hosted
  // daemon): it rides with all its tools, as before.
  enum class Tools : uint8_t { NotAsked = 0, NotHeld, Held };
  Tools tools = Tools::NotAsked;
  std::vector<std::string> readers;
  // The service refused the token this entry goes with (token_refusals.h, stamped by the host): `auth` is 0 then.
  bool refused = false;
  // An entry before it in the list has the same name (a list an earlier version stored; connectorSetError refuses a new one). A token
  // is found by the name, so it is that one's: this entry goes without, on every wire (bearerOf).
  bool nameTaken = false;
};

// Does the device itself ask this tool server (lane E2-ASK2): one it dials, once the owner approved it, and one he gave to an AI
// provider, whose tools that change something go through the device too. Enabled, with an address.
inline bool deviceAsks(const ConnectorInfo& c) {
  return c.kind == "mcp" && c.enabled && !c.url.empty() && (c.approved || !c.deviceDialed);
}

// One reading of an entry, for everybody who asks (lane E2-ASK1).
// connectorOn: a field that is on or off ("en"): on for `true` and for a whole number other than 0, off for anything else.
// connectorEntry: the entry as parseConnectorsJson gives it. "dev" counts as set unless it says no (0, false, null, missing): a mark
// that says neither, such as "1" in quotes, keeps the server from every provider "prov" does not name. "appr" is an approval as a
// whole number other than 0 and as nothing else, `true` included.
bool connectorOn(ArduinoJson::JsonVariantConst v);
ConnectorInfo connectorEntry(ArduinoJson::JsonObjectConst c);
// What GET /api/connectors tells the page of an entry: what connectorEntry read of it, no secret. "appr" is 1 or 0, and not there
// while nothing is written there (nobody has answered yet). Returns that reading.
ConnectorInfo connectorCard(ArduinoJson::JsonObjectConst c, ArduinoJson::JsonObject out);

// Parse the connectors NVS blob (a JSON array of entries; shape in connectors.h)
// into ConnectorInfo, NON-SECRET fields only (the device resolves the actual
// token/OAuth secrets separately). Returns the number written to `out` (<= maxN).
// If `totalEntries` is non-null it receives the number of array elements SEEN -
// including any past maxN and any nameless ones - so a caller can detect and
// LOUD-LOG a silent drop (the Info[8]-vs-kMaxConnectors regression). A malformed
// or non-array blob yields 0. Nameless entries are skipped (not written) but are
// still counted in totalEntries. This is the single no-silent-drop parser shared
// by the catalog/attach path and locked by host tests.
int parseConnectorsJson(const char* blobJson, std::vector<ConnectorInfo>& out,
                        int maxN, int* totalEntries = nullptr);

// Resolves the bearer for one connector (device: static tok or OAuth mint).
// Returns "" when unauthenticated (attach proceeds; provider surfaces the 401).
using BearerFn = std::function<std::string(const ConnectorInfo&)>;
// The token `c` is sent with. Every wire asks here.
inline std::string bearerOf(const ConnectorInfo& c, const BearerFn& bearer) { return bearer && !c.nameTaken ? bearer(c) : std::string(); }

// Provider availability + the resolved current head, for catalog framing.
struct ProviderState {
  bool openaiKeyed = false;
  bool anthropicKeyed = false;
  bool mistralKeyed = false;
  // Verify-cache result per provider: 1 = a live call succeeded, 0 = a live call
  // was REJECTED (bad key / no access), -1 = never checked. Lets the catalog say
  // "verified" vs "key present, unverified" vs "key REJECTED" instead of trusting
  // key-presence as if it were validity (the owner's "truly tested, not guessed").
  int8_t openaiVerified = -1;
  int8_t anthropicVerified = -1;
  int8_t mistralVerified = -1;
  // Capability-validation mode (W3b, from store::capProbe): 0 = off (trust key
  // presence, make NO "verified" claim), 1 = passive (default - report the verify
  // cache), 2 = active (passive + periodic re-verify). Only mode 0 changes the
  // catalog text; 1 and 2 render identically (both read the same cache).
  int8_t capProbe = 1;
  std::string currentHost;  // "openai" | "anthropic" | "mistral" | custom | ""
  // Whether a Mistral HEAD turn carries the Mistral Studio connectors (true = the
  // device's historical wiring: they attach to the single-shot head turn). false =
  // Studio connectors run ONLY on spawned mistral sub-agents: the catalog says so and
  // connectorScope reports them SubsessionsOnly even with mistral as the head.
  // Measured 2026-09-27: a Conversations call that carries a Studio connector AND the
  // head's strict response_format json_schema never answers (Mistral's edge closes
  // the stream at 60 s, 3 of 3), while the same call without the schema returns real
  // calendar events in ~5 s - which is exactly the sub-agent's free-text call.
  bool mistralHeadCarriesStudio = true;
  // CUM-537: a Mistral workspace probe is queued or running right now (queued by a
  // connector save or at boot), so an unchecked Studio connector reads "being
  // checked" instead of "not checked".
  bool mistralProbePending = false;
  // The file store can keep a generated file: an SD card on the device, the
  // durable volume on a Virtual Nimbus. Every file route below needs it.
  bool fileStoreReady = false;
  // Provider-file capture is wired (the device's provider_file_fetch). A Virtual
  // Nimbus has none yet, so it never promises a file a sub-agent builds.
  bool fileCapture = true;
  // The device's own PDF writer (the files.pdf tool: headings, text and simple
  // tables, no charts) is registered.
  bool pdfWriter = false;
  // CUM-821: what holds each provider off right now - the pause switch (the owner, the
  // overall spending limit, its own monthly limit), a billing or key park, its monthly
  // budget - the same HeadPause the per-turn [THIS TURN RUNS ON] line reads. A held-off
  // provider renders PAUSED with the reason and when it lifts, never "available", and is
  // never offered as a spawn target or as the route for web or long work.
  HeadPause openaiPause;
  HeadPause anthropicPause;
  HeadPause mistralPause;
  // The chosen head's own (Chat seam) state: the "You are currently running on" and
  // "(YOU are here)" lines read it, the rows above read the Spawn seam. A Chat-only 403
  // on the head moves every turn elsewhere while its sub-agents still run.
  HeadPause hostPause;
  // The MODEL the current head runs on ("" when unknown). A head model that
  // refuses a provider's built-in connectors (mistral-large-4-0 refuses Mistral's
  // with HTTP 400, code 3004) can never run that provider's connectors on its own
  // turns: the wire drops them after one refused request, so the catalog and
  // connectorScope must route them to a spawned sub-agent instead (lane CONN).
  std::string headModel;
  // CUM-822: the head's own web.search tool (Tavily) is listed: its key is present and its
  // budget is open.
  bool webSearchTool = false;
};

// --- Code sandbox and file delivery: ONE rule (wf_plan 3 and 4a) ---------------
// The Code sandbox switch (Abilities) is the only control for the hosted
// code_interpreter: it is never a connector card. applyCodeSandbox removes every
// stored code_interpreter entry (a card for any provider, enabled or not, built-in
// or an empty-URL MCP entry - each of these once hid OpenAI's sandbox or rode the
// OpenAI wire as server_url "") and, when `on`, adds the built-in for openai and
// mistral, the two providers that host one. Every connector list a wire is built
// from passes through it (device, Cumulo-routed head with on=false, Virtual Nimbus).
void applyCodeSandbox(std::vector<ConnectorInfo>& cs, bool on);

// Whether the list puts code_interpreter on `head`'s wire ("openai" | "mistral").
bool codeInterpreterOnWire(const std::vector<ConnectorInfo>& cs, const char* head);

// How a PDF (or another generated document) can reach the owner on this device, in
// the order tried: an openai sub's code_interpreter (needs an OpenAI key and the
// Code sandbox switch), an anthropic sub's sandbox (needs an Anthropic key; the sub
// saves the file under /mnt/session/outputs/), else the device's own PDF writer.
// A provider ps.*Pause holds off is no route (CUM-821): the next one is tried, the
// writer route says "devicepaused", and with no route the blocker is its pause fact.
// Both sandbox routes need capture and every route needs the file store. The PDF
// line, the CODE SANDBOX line, the code_interpreter caps line, the web status line
// and the spawn routing of a file task all read this one rule, so they can never
// disagree (critique B1).
enum class PdfPath : uint8_t { None, OpenAiSandbox, AnthropicSandbox, DeviceWriter };
struct PdfRoute {
  PdfPath path = PdfPath::None;
  std::string blocker;        // model-facing reason when path == None ("" otherwise)
  const char* slug = "";      // machine slug for the web status line (frozen once shipped):
                              // openai | anthropic | device | devicepaused | nostore | nocapture |
                              // paused | sandboxoff | nokey
};
PdfRoute pdfRoute(const std::vector<ConnectorInfo>& cs, const ProviderState& ps);
// The provider a file task's sub-agent runs on for this route ("" = none: the
// device writer needs no sub, and None has no route).
const char* pdfRouteProvider(const PdfRoute& r);

// Whether `model` is a Mistral model recorded to refuse the built-in connectors
// (the mistral-large-4 family: HTTP 400 "does not support builtin connectors",
// code 3004, recorded 31 Oct on mistral-large-4-0 and replayed by the wire tests
// on mistral-large-4-1). The provider may serve them on a given day (4 Nov it
// served web_search on mistral-large-4-0), so this is the CONSERVATIVE routing
// fact, not a weather report: a sub-agent spawn always works, a head-turn promise
// breaks whenever the refusal fires. Pure, host-tested.
bool modelRefusesBuiltinConnectors(const std::string& model);

// A known connector the UI can describe / link even before it is configured.
struct KnownConnector {
  const char* id;             // stable catalog id (matches ConnectorInfo.type)
  const char* displayName;    // "GitHub"
  const char* providers;      // comma list where it can attach, e.g. "openai,anthropic,mistral"
  const char* kind;           // suggested kind: "mcp" | "connector" | "builtin"
  const char* connectorId;    // default OpenAI first-party connector_id ("" if none)
  const char* credentialLabel;// what the owner pastes, e.g. "GitHub PAT (ghp_…)"
  const char* oneLine;        // one-line capability blurb
  const char* docsSlug;       // anchor into docs/connectors.md, e.g. "github"
  const char* caps;           // real per-provider capability/limit surfaced to the
                              // model + UI, e.g. "Mistral: draft/read only - NO send.
                              // OpenAI (send-scoped token): send." "" = no caveat.
  // Lane E2-SIGN1: the service's own public tool server, which the Nimbus calls itself ("any" in `providers`: that way only);
  // "" when it has none. `signin`: the person signs in there in his browser, and pastes nothing.
  const char* url = "";
  bool signin = false;
};

// The shipped Tier-1 catalog (+ Mistral built-ins). Returned by ref; count out.
const KnownConnector* knownConnectors(int& countOut);

// E2-Z32 (ruling 136 item 1): the catalog connectors a keyed provider could run that are not in use: not added
// yet, or added and turned off (catalog order; document_library and code_interpreter left out). The rule engine
// 1's [PROVIDERS & CONNECTORS] lines use; engine 2 names them for the owner.
struct ConnectorSetup {
  enum State { NotAdded, Off };
  std::string id;
  State state = NotAdded;
  bool mistral = false;   // a Mistral key could run it (authorized in Mistral's console first)
};
std::vector<ConnectorSetup> connectorSetups(const std::vector<ConnectorInfo>& cs, const ProviderState& ps);

// --- prov routing guard (CUM-255) ---------------------------------------------
// A LAN/private MCP URL must NEVER be forwarded to a provider's cloud head: the
// head cannot reach a private address and the request dies HTTP 424, killing the
// whole turn. Found live (CUM-61): a device-dialed entry with `prov` omitted
// defaulted to "any", so attachOpenAIWire forwarded its LAN URL to OpenAI. The
// guard is fail-closed and lives at the config/attach level: a bad entry degrades
// THAT tool, never the turn.

// True only when `url` is an address a provider's cloud could actually dial: an
// http/https URL whose host is not loopback, a private/link-local IP literal, or
// an mDNS `.local` name. Empty / non-http(s) / private -> false. Pure, host-tested.
bool urlRoutableToProviderHead(const std::string& url);

// The single routing predicate the three attach builders use. Returns true only
// when connector `c` may be forwarded to the named provider head
// ("openai"|"anthropic"|"mistral"). Fail-closed:
//   - disabled or prov mismatch (an unknown/future prov matches NO head) -> false;
//   - a device-dialed entry left at the default prov "any" is device-side only
//     (the device dials it; it is never handed to a head) -> false;
//   - any entry whose URL would ride the wire but is not cloud-routable -> false
//     (keyed on url PRESENCE, not kind, so a connector entry that falls back to
//     server_url cannot smuggle a private URL past the guard).
bool forwardsToProviderHead(const ConnectorInfo& c, const char* head);
// Whether an "openai" or "anthropic" request holds the connector, `bearer` its token: the one rule of attachOpenAIWire and
// attachAnthropicWire for the owner's own (not the built-ins). Lane E2-CON1.
bool onProviderWire(const ConnectorInfo& c, const char* head, const std::string& bearer);

// Config-time validation for one connector entry (empty = safe to save). Returns
// a short, owner-facing error when the entry would be forwarded to a provider
// head but carries a private/unroutable URL, so the misconfig can fail at SAVE
// time with a clear next step, not mid-turn. Intended caller: the token-gated
// connectors save endpoint (POST /api/connectors), which rejects the save and
// surfaces the string. The turn path does NOT depend on it - forwardsToProviderHead
// already keeps a bad entry off the head regardless of whether the save was gated.
std::string connectorConfigError(const ConnectorInfo& c);
// The same for a whole list, as the device and a hosted Nimbus check it on every save but a removal: the first entry's error, or a
// name that stands twice. A save, an approval and a token find their entry by its name, so of two they always take the first.
std::string connectorSetError(const std::vector<ConnectorInfo>& cs);
// As many as a stored list can hold (3,500 B), for a check that looks at all of them and not at the 24 that are used.
constexpr int kEveryConnector = 3500;

// What a page's `patch` holds, as a list: one entry, several with a comma between them, or a list of them (ruling 747: the page's
// raw box adds or replaces by name and never takes an entry out it does not name). False: none of these, or one without a name.
bool connectorPatches(const std::string& text, ArduinoJson::JsonDocument& list, std::string& error);
// The stored entry a page's `patch` is for: the first of its name, else one without a name of the patch's type (typed by hand; its
// card's Save gives it the name, and it keeps its token). Null: there is none.
ArduinoJson::JsonObject connectorForPatch(ArduinoJson::JsonArray list, ArduinoJson::JsonObjectConst patch);
// Puts a page's `patch` into the list: over the entry it is for, or as a new one. A blank tok or oauth in it keeps the stored one.
// Another address is another service (v6.6.0): the owner's answers, the pasted token and the sign-in were for the one before, and
// go; a token in the patch itself is for the new one.
void patchConnector(ArduinoJson::JsonArray list, ArduinoJson::JsonObjectConst patch);
// Takes the `nth` entry (from 0) of that name out: the one whose card was pressed, also of two with one name.
void removeConnector(ArduinoJson::JsonArray list, const char* name, int nth);

// --- attach builders (append to an existing request/agent JsonDocument) -------
// `builtinsOnly` (CUM-242 x1 item 2): when true, ONLY provider built-in tools are
// advertised (kind=="builtin"); the account's PRIVATE connectors (remote MCP +
// first-party) are skipped. A Cumulo-routed session sets this - it runs under the
// shared router org key, so the owner's private MCP servers / first-party
// connectors (authenticated against the owner's OWN provider account) must not
// ride the request; only the generic built-ins do. A direct-key session leaves it
// false and advertises built-ins + the account's private connectors. This is the
// per-route advertisement split that lets the orchestrator distinguish what a
// cumulo/<model> head brings vs a direct <model> head.
void attachOpenAIWire(JsonDocument& d, const std::vector<ConnectorInfo>& cs, const BearerFn& bearer,
                      bool builtinsOnly = false);
void attachMistralWire(JsonDocument& d, const std::vector<ConnectorInfo>& cs,
                       bool builtinsOnly = false);
// A SCRATCH doc (never sent) whose root carries this key set to true asks
// attachMistralWire for each Studio connector's device identity as well:
// "device_name" and "device_type" ride beside its connector_id. Connector
// provenance reads it to resolve a wire id back to what the owner and the head
// call the connector (a custom Studio connector rides by UUID). A real request
// never carries the key, so the wire stays byte-identical. Every attach hook
// (device and Virtual Nimbus) passes the doc straight to attachMistralWire, so
// both honor it with no wiring of their own.
inline constexpr char kMistralIdentityProbe[] = "nimbus_identity";
// Each entry of mcp_servers[] needs its tools[] entry, which the caller makes with anthropicToolset (lane E2-ASK2): only its
// reading tools are on when the device holds its list. Until then the entry carries their names under kReadersNote, a field the
// provider does not know: anthropicToolset takes it out. `helper`: the managed agents' shape, whose configs are a list.
inline constexpr char kReadersNote[] = "nimbus_readers";
void attachAnthropicWire(JsonDocument& agentBody, const std::vector<ConnectorInfo>& cs,
                         const BearerFn& bearer, bool builtinsOnly = false);
void anthropicToolset(ArduinoJson::JsonObject server, ArduinoJson::JsonObject toolset, bool helper);

// --- model + UI text ----------------------------------------------------------
// The "[PROVIDERS & CONNECTORS]" block injected into every turn's context,
// provider-aware: the current host's connectors are marked callable on the
// model's OWN turns; the rest are reachable only via a sub-agent spawn.
std::string catalogText(const std::vector<ConnectorInfo>& cs, const ProviderState& ps);

// The known-catalog as a JSON array string, for GET /api/connectors.
std::string knownCatalogJson();

// The Mistral workspace connector id a device connector maps to (the id Mistral's
// Conversations API + GET /v1/connectors use, e.g. gcal -> "google_calendar"). An
// owner-set explicit connector id wins UNLESS it is an OpenAI-namespace default
// ("connector_*" carried by the known-catalog); those map through the canonical
// table by type/name. Shared by attachMistralWire (the wire attach) and the
// workspace probe (which asks Mistral which of these its workspace lists), so the
// two never drift on the id.
std::string mistralConnectorId(const ConnectorInfo& c);

// --- Mistral workspace probe (the Studio-connector usability signal) ---------
// A Mistral Studio connector has no device credential: it is referenced by id on
// the Conversations request and Mistral runs it server-side. The honest usability
// signal is whether the configured key's WORKSPACE lists that connector as active
// in GET /v1/connectors. `is_authenticated` is NOT that signal: measured live
// (2026-09-27) a key whose listing says google_calendar is_authenticated:false ran
// google_calendar_list_events server-side and returned the owner's real events. So
// listed + active => usable (attach it and let Mistral enforce); is_authenticated
// is kept only as a hint ("results may come back empty until it is connected").
//
// Storage is two newline-delimited id sets ("\nname\nid\n...") rather than vectors
// of strings: the device keeps this for its whole uptime, and one small block per
// set fragments its scarce internal heap far less than ~40 tiny allocations.
struct MistralWorkspace {
  bool probed = false;   // a definitive workspace answer has landed
  std::string listed;    // ids (name AND uuid) of items listed AND active: usable
  std::string signedIn;  // the subset reporting is_authenticated:true (hint only)
  bool isListed(const std::string& id) const;
  bool isSignedIn(const std::string& id) const;
};

// Upper bound on items read from one probe. Above the probe's page_size (100), so a
// full page can never be truncated into a false "not listed".
constexpr int kMistralWorkspaceMaxItems = 128;

// Parse a GET /v1/connectors body ({items:[{id,name,active,is_authenticated,...}]}).
// `listedOut` receives the identifiers (the name and, when present, the uuid id -
// the Conversations API accepts either as connector_id) of every item that is not
// explicitly inactive (an absent `active` counts as active); `signedInOut`
// (optional) the identifiers of the subset whose is_authenticated is true. Returns
// false when the body is not the expected shape (not JSON, no items[] array: an
// HTTP/transient error) - the caller then keeps its last answer; that is "no
// signal", never "nothing listed".
bool parseMistralWorkspaceConnectors(const char* body, std::vector<std::string>& listedOut,
                                     std::vector<std::string>* signedInOut = nullptr);

// Fold one probe body into `ws`: a parseable body REPLACES the whole answer (a
// connector removed from the workspace drops out) and sets probed; an unparseable
// one leaves `ws` untouched. Returns whether the body parsed.
bool noteMistralWorkspaceProbe(MistralWorkspace& ws, const char* body);

// True for a Mistral Studio connector: prov=mistral, kind=connector.
bool isMistralStudioConnector(const ConnectorInfo& c);

// The provider that runs an ENABLED connector a model referred to by `name` - its
// device name, catalog type, Mistral workspace id (gcal -> google_calendar) or
// connector id, with case and '.'/'-' folded - for the unknown-tool recovery text
// (CUM-538: a Mistral head called `gcal` as a tool). Returns the entry's prov
// ("mistral", "openai", "anthropic", or "any"); "" when no enabled, provider-run
// connector matches. A device-dialed MCP server is skipped: its tools are
// registered on the device itself, so the callable-tool list is the right answer.
std::string connectorProviderForName(const std::vector<ConnectorInfo>& cs, const std::string& name);
// The entry a name stands for by the same rule, also a switched off or device-dialed one; an enabled one first. Null: none.
const ConnectorInfo* connectorNamed(const std::vector<ConnectorInfo>& cs, const std::string& name);

// --- connector provenance (CUM-536) -------------------------------------------
// A Mistral sub-agent with the Google Calendar connector attached answered "fetch
// this week's events" in 0.46 s with an invented week, never calling the
// connector; the head presented it as the owner's calendar and stored it as a
// memory. The provider's own record (a `tool.execution` entry per tool run in the
// Conversations response) shows whether a connector actually ran; these helpers
// turn that into an honest marker on the delivered result.

// True for a provider BUILT-IN tool (web_search, web_search_premium,
// code_interpreter, image_generation, document_library): its tool.execution entry
// is not a connector call.
bool isProviderBuiltinTool(const std::string& name);

// One connector that rode a sub-agent request: the wire id (a Mistral workspace id
// such as google_calendar, or a custom connector's UUID) and, when known, the
// device-side name and type it was configured under ("" = unknown). Implicit from
// a bare id so a caller with only wire ids keeps working.
struct AttachedConnector {
  std::string id;     // connector_id on the wire
  std::string name;   // device name ("crm", "work-cal"); "" = unknown
  std::string type;   // device type / catalog id ("gcal", "notion"); "" = unknown
  AttachedConnector(const char* wireId = "") : id(wireId ? wireId : "") {}
  AttachedConnector(std::string wireId, std::string devName = "", std::string devType = "")
      : id(std::move(wireId)), name(std::move(devName)), type(std::move(devType)) {}
};

// The display name ("Google Calendar") of the first attached connector a sub-agent
// task asks for; "" when it names none of them. A catalog connector shows its
// catalog name (resolved from the device type when the wire id is not a catalog
// id); any other shows its device name, else its wire id. The task asks for one
// when `skill` names it exactly, or the task text, case-insensitively on word
// boundaries, mentions:
//   - an owner-data phrase ("my calendar", "calendar events", "'s inbox",
//     "Linear issues", "Notion page", "post it in slack", "my repos", ...);
//   - for a catalog connector, its display name, catalog id or standard wire id,
//     EXCEPT a catalog name that is an ordinary English word (linear, notion,
//     slack): research text ("explain linear regression", "the notion of", "some
//     slack in the plan") uses those words without meaning the connector, so for
//     them only a phrase counts. Linear's prepositional phrases need the capital,
//     as written or at a sentence start ("in Linear", "In Linear,"), and not
//     followed by another capitalized word ("from Linear Algebra Done Right" is a
//     title). The name the owner gave a catalog connector never counts (a Notion
//     connector named "notes" does not claim "the meeting notes");
//   - for a connector outside the catalog, its wire id, device name or type: bare
//     when it cannot be an ordinary word (a digit, a separator, a space or mixed
//     case: "crm_x", "crm-eu", "HubSpot"), else only in an owner-data
//     frame ("my notes", "our crm", "from crm", "the notes connector").
// A heuristic: a task that names none of these (e.g. "is Friday free?") is not
// marked, so the sub system prompt's no-invention rule is the backstop.
// `askedIdOut` (optional) receives the matched wire id.
std::string connectorAskedFor(const std::string& task, const std::string& skill,
                              const std::vector<AttachedConnector>& attached,
                              std::string* askedIdOut = nullptr);

// Whether a tool.execution named `toolName` counts as a run of the asked
// connector (wire id `askedId`, "" = none asked) among `attached`: a built-in
// never counts; a run named for ANOTHER attached connector (gmail_search when
// Google Calendar was asked, crm_search when a custom "crm" rode beside it) does
// not count; a run named for the asked one, or one no attached connector claims
// (nameless, unrecognized), counts - real data is never called a guess on a
// naming hunch. A run is named for a connector when it starts with its wire id,
// catalog id, device name or device type, then "_" or the end.
bool countsAsConnectorRun(const std::string& toolName, const std::string& askedId,
                          const std::vector<AttachedConnector>& attached);

// The connectors a Mistral request carries, read from its tools[] (connector_id,
// plus device_name/device_type when `doc` is a kMistralIdentityProbe scratch doc).
std::vector<AttachedConnector> mistralAttachedConnectors(const JsonDocument& doc);

// The marker that opens a result whose task asked for `displayName` while the
// connector never ran: "The Google Calendar connector was NOT called. The text
// below is the model's own guess, not your calendar."
std::string connectorNotCalledNote(const std::string& displayName);

// What the workspace answer says about one connector (NotApplicable unless it is a
// Mistral Studio connector). Matches on mistralConnectorId, the id the wire sends.
ConnectorInfo::Workspace mistralWorkspaceState(const ConnectorInfo& c, const MistralWorkspace& ws);

// The single credential-state rule every surface shares (model catalog, wire-side
// capability scope, GET /api/connectors, the Capabilities table) on the device AND
// on a hosted instance: builtin -1 (provider-side); static token 1; OAuth ->
// `oauthState` (the caller's live mint outcome, -1 when none yet); Mistral Studio
// connector -> 1 when listed + active in the workspace, else 2 (unprobed included:
// fail-closed); anything else 2 (credential required but missing).
int8_t connectorAuthFor(const ConnectorInfo& c, const MistralWorkspace& ws, int8_t oauthState);

// Stamp `auth` and `workspace` on every entry with the rule above. `oauthState`
// resolves an OAuth entry's live mint outcome (nullptr => -1, no live signal).
using OauthStateFn = std::function<int8_t(const ConnectorInfo&)>;
void applyConnectorAuth(std::vector<ConnectorInfo>& cs, const MistralWorkspace& ws,
                        const OauthStateFn& oauthState = nullptr);

// Whether any ENABLED entry is a Mistral Studio connector, i.e. whether the (large,
// ~300 KB) workspace probe is worth fetching at all.
bool wantsMistralWorkspaceProbe(const std::vector<ConnectorInfo>& cs);

// CUM-537: whether a connectors save (or boot) should queue the workspace probe:
// the STORED set has an enabled Studio connector the current answer does not list
// as usable (no answer yet counts). It looks at the whole set, not at what one
// save changed, so while such a connector stays enabled every save re-checks -
// the owner may have just connected it in Mistral. When every enabled Studio
// connector is listed, nothing is queued. The same rule a Virtual Nimbus applies
// on a connectors write.
bool mistralWorkspaceStale(const std::vector<ConnectorInfo>& cs, const MistralWorkspace& ws);

// A spawn skill that asks a sub-agent to BUILD A FILE ("code_interpreter", or the
// "deliver-pdf" playbook's id). Such a spawn runs where the file can come back
// (pdfRoute) and an anthropic sub is told where to save it.
bool isFileSkill(const std::string& skill);

// --- the last good workspace answer, kept on flash -----------------------------
// A restart used to drop every confirmed Studio connector back to "not checked"
// until a ~300 KB probe landed again, which on a busy device could take the whole
// uptime (Lumi, 21 Oct: no probe finished on any boot). The device keeps the last
// good answer in a small file, loads it at start and writes it only when a fresh
// answer lands; a failed check never replaces it. The file names the key it was
// learned under by a short SHA-256 tag (never the key itself), so an answer learned
// under one Mistral key is never read under another.
std::string mistralKeyTag(const std::string& key);
std::string dumpMistralWorkspace(const MistralWorkspace& ws, const std::string& keyTag);
// Fills `ws` (probed) from a dump learned under `keyTag`; false (and `ws`
// untouched) for any other key, an empty tag, or a file that is not a dump.
bool loadMistralWorkspace(const std::string& text, const std::string& keyTag,
                          MistralWorkspace& ws);

// How many tools a Mistral request carries from this set: exactly what
// attachMistralWire adds (built-ins and Studio connectors).
int mistralWireToolCount(const std::vector<ConnectorInfo>& cs);
// The slow re-check: while an enabled Studio connector is unconfirmed, the device
// queues a fresh workspace check this often instead of giving up after the probe
// queue's few quick tries (the old behaviour left it "not checked" until a restart).
constexpr uint32_t kWorkspaceRecheckMs = 30u * 60u * 1000u;
// Above this many, the web page warns that Mistral turns get slow: each one rides
// the synchronous Conversations call, which the device stops waiting for at ~60 s.
constexpr int kMistralToolsAdvised = 2;

// The web card's workspace state for one connector, as a machine slug the page
// maps to a badge (CUM-537):
//   ""          not a Mistral Studio connector, or listed (usable);
//   "checking"  the probe is queued or running and it is not listed yet (not
//               checked, or not listed by the last answer);
//   "unchecked" not checked yet, and nothing is queued (no Mistral key, or the
//               last check could not run);
//   "unlisted"  checked, nothing pending: the workspace does not offer it
//               (connect it in Mistral).
const char* studioCardState(const ConnectorInfo& c, const MistralWorkspace& ws, bool probePending);

// The head a turn actually runs on - the turn engine's resolution rule, shared so the
// catalog's "YOU are here" (ProviderState.currentHost) can never name a different
// head than the one the turn dispatches to: an explicit `orchHost` pin while
// `keyed(pin)`, else the first provider in the comma-separated `priority` for which
// `keyed(slug)` is true, else `routerFallback` (the keyed router head, "" if none),
// else any other keyed provider (registry order, then "custom"); with no key anywhere
// the pin, else the bare first priority token. A null `keyed` trusts the pin and keys
// nothing else. Tokens are whitespace-trimmed.
std::string resolveHeadHost(const std::string& orchHost, const std::string& priority,
                            const std::function<bool(const std::string&)>& keyed,
                            const std::string& routerFallback);

// Ruling 746: who answers never changes by itself. The pin to store after `saved`'s key was written or cleared; "" leaves the pin
// as it is. `was`/`now`: the head before and after (resolveHeadHost). `works(slug)`, asked after the write: a key that no
// answer of the provider has refused. While the place that answered still works it keeps answering; when it holds a refused key, the
// provider whose key he saved takes over.
std::string headAfterKey(const std::string& was, const std::string& now, const std::string& saved,
                         const std::function<bool(const std::string&)>& works);

// --- capability scope (CUM-159) ----------------------------------------------
// Where a connector capability is reachable FROM. This is the machine-readable
// sibling of the "callable on YOUR OWN turns vs reachable only by spawning a
// sub-agent" prose that catalogText() renders (orch_connectors_wire.cpp) - the
// two encode the SAME rule and must stay in sync. The device web UI Capabilities
// table badges each connector row with one of these:
//   OrchestratorDirect - the head can use it on its own turns: a keyed + enabled
//                        connector on the CURRENT host provider (credential ok).
//   SubsessionsOnly    - reachable ONLY by spawning a sub-agent on the connector's
//                        provider: a keyed + enabled connector on a NON-host one.
//   Unavailable        - not usable now: provider unkeyed, connector disabled, or
//                        its credential failed / is missing.
enum class CapScope : uint8_t { OrchestratorDirect = 0, SubsessionsOnly = 1, Unavailable = 2 };

// Machine slug (FROZEN once shipped - it rides /api/tools and HIL reads it) and
// the short human label for the web badge.
const char* capScopeSlug(CapScope s);
const char* capScopeLabel(CapScope s);

// Classify one connector for a head currently running on ps.currentHost. Pure and
// host-tested; mirrors the callable-here-vs-spawn decision in catalogText().
CapScope connectorScope(const ConnectorInfo& c, const ProviderState& ps);

}  // namespace orch
}  // namespace nimbus
