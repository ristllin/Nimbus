#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <initializer_list>
#include <string>

#include "nimbus/orch/rbac.h"            // Role / Perms / Quota
#include "nimbus/orch/tool_groups.h"     // ToolClass - group, taint and effect class
#include "nimbus/orch/vector_memory.h"   // kOwnerNs / kSharedNs / kMcpNs
#include <vector>

#include "nimbus/orch/world.h"  // ToolInfo (name+description) for the manifest

// tool_registry - the on-device tool backend + a minimal MCP (Model Context
// Protocol) JSON-RPC 2.0 dispatcher. Every tool is name + description + JSON
// input-schema + handler + a uniform ToolResult{success, output, error};
// dispatch validates the name, runs the handler, and returns a structured
// result.
//
// This is the SINGLE source of truth for tools (locked decision: an on-device
// MCP server exposing memory.* / session.* / device.*). Two consumers read it:
//   - the orchestrator bridge advertises list() to the LLM as native
//     function-calling tools and routes tool calls back through dispatch();
//   - an external MCP client (Ph4, over the LAN) speaks JSON-RPC to handleRpc().
// Both go through the same registry, so the capability manifest, the LLM's tool
// list, and what actually executes can never drift apart.
//
// Portable + Arduino-free (ArduinoJson only, host-safe) -> unit-tested via
// pio test -e native. Handlers are injected by the device (Ph2+ wires the real
// memory/session handlers); the registry itself owns no device state.
namespace nimbus {
namespace orch {

// ToolResult::code of a failure whose words state the owner's account (no key, a refused one, an empty credit, a limit):
// a chat that is not the owner's is never shown them (the model reads them). Lane E2-FIX610, set where the error is made.
inline constexpr char kToolCodeAccount[] = "account";
// The same where the device told the person of this failure itself, in a line of its own (lane E2-SML4).
inline constexpr char kToolCodeAccountTold[] = "account-told";

// The uniform tool result. `output` is the tool's text result; `error` is set
// (and success=false) on failure. Never throws - a handler reports failure in-band.
struct ToolResult {
  bool        success = true;
  std::string output;
  std::string error;
  // A machine outcome for callers that must count results, never parse words.
  // Empty for most tools; the memory write tools set stored, duplicate, queued or
  // refused (memory_tools.h kMemOutcome*).
  std::string code;
  // Lane E2-ASK2: a failure after which it may have gone through all the same, or a part of it did: a file Telegram did not
  // confirm, the first of two spoken notes, a helper whose start got no answer. Nothing may say "nothing was sent" of it.
  bool unsure = false;

  static ToolResult ok(const std::string& out) { return {true, out, "", ""}; }
  static ToolResult fail(const std::string& err) { return {false, "", err, ""}; }
  // The mark kToolCodeAccount: the text states the owner's account. `others`: what a chat that is not his gets in its
  // place, in the field the result does not use (lane E2-SML2, ChatBinding::dispatchCall, the one place that chooses);
  // "" on a failure: ToolRegistry::unavailableText.
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  static ToolResult failAccount(const std::string& err) { return {false, "", err, kToolCodeAccount}; }
#else
  static ToolResult failAccount(const std::string& err) { return fail(err); }   // the earlier engine reads no mark
#endif
  static ToolResult failAccount(const std::string& err, const std::string& others) {
    return {false, others, err, kToolCodeAccount};
  }
  static ToolResult okAccount(const std::string& out, const std::string& others) {
    return {true, out, others, kToolCodeAccount};
  }
};

// WHO is making this call (v3.7.0 - the per-principal data boundary). A tool
// handler cannot decide what a caller may read or write without this, and it
// CANNOT be ambient state: dispatch happens concurrently on the turn task
// (tg_poll) and the web/MCP task (AsyncTCP), so a file-static "current
// principal" would race between them. It is therefore threaded explicitly
// through every dispatch path.
//
//   ns    - the data namespace this caller reads/writes by default. For a turn
//           it is the routing chat ("1001", "web", "voice"…); for the LAN MCP
//           endpoint it is kMcpNs. EMPTY means "unattributed" and is treated as
//           the most restrictive case by policy, never as a wildcard.
//   owner - this caller may read/write the SHARED namespace (device-level
//           facts). The device sets it for the owner's chats and the
//           token-authenticated local surfaces; a Telegram member never has it.
struct Principal {
  std::string ns;
  bool        owner = false;    // == role Admin; kept as the fast path every rail reads
  Role        role = Role::Unknown;
  Quota       quota;            // this tenant's explicit overrides (0 = role default)
  uint32_t    pinsUsed = 0;     // permanent entries already held (pin budget)
  // Lane E2-CURE: the most bytes one page of a file gives the model that asks (0: the tool's own page). Not a right of the
  // caller: the engine sets it per call, from the body its head takes.
  uint32_t    readPage = 0;

  bool valid() const { return !ns.empty(); }
  Perms perms() const { return permsFor(role); }
};

// The reserved namespace constants (kOwnerNs / kSharedNs / kMcpNs) live in
// vector_memory.h - the lowest layer that persists them.
// NOTE: there is deliberately no principalForChat(chatId, isOwner) helper.
// It existed, it guessed `role = isOwner ? Admin : User`, and its comment
// promised the device would "refine" that from the tenant table. Nothing did,
// so every RBAC rail read a role nobody had set and roles/quotas did nothing on
// the real turn path. A Principal must be built from an actual role - use
// principalForRole below, whose caller has to supply one.

inline Principal principalForRole(const std::string& chatId, Role r, const Quota& q = {}) {
  const bool admin = (r == Role::Admin);
  Principal p;
  p.ns = nsForChat(chatId, admin);
  p.owner = admin;
  p.role = r;
  p.quota = q;
  return p;
}

// A handler receives the validated call arguments as a JSON object view (a view
// into a document the dispatcher keeps alive for the call), plus the calling
// Principal, and returns a result.
using ToolHandler = std::function<ToolResult(ArduinoJson::JsonObjectConst args,
                                             const Principal& who)>;

struct Tool {
  std::string name;         // "memory.search"
  std::string description;  // one-line, shown to the model
  std::string schemaJson;   // JSON Schema for arguments (MCP inputSchema); may be "{}"
  ToolHandler handler;
  // ADVERTISEMENT scope (W14) - never a security boundary, which stays the
  // handler's own check (see the ToolPolicy note below). This exists because
  // the composed prompt listed EVERY tool to EVERY conversation: a guest was
  // told the assistant could call skill.save / tenant.set_role / loop.create,
  // it tried, the handler refused, and the guest got a confused walk-back -
  // plus a description of the owner's admin surface. `adminOnly` keeps such a
  // tool out of a non-admin turn's list, restoring "advertised == callable".
  bool adminOnly = false;
  // Comma-separated argument names the handler reads that the schema does not offer the
  // model (an alias, a first-party flag). They are read, so they are not "unknown".
  std::string alsoReads{};
  // The registration spec's class (tool_groups.h): group, taint, effect class. Declared
  // here only by setClass (a tool registered at runtime); otherwise classOf reads the
  // class table, whose default for a name with no row is outside content with effects.
  bool      hasClass = false;
  ToolClass cls{};
  // A router (`more`) only reaches other tools, each through a full dispatch with the
  // caller's Principal; see ToolRegistry::setRouter.
  bool router = false;
  // E2-OWN1 (review args-2/3): a remote server's tool, registered with the SERVER's schema: the server judges its
  // argument types, and its schema's words are outside content, so neither the type check nor the listing's
  // argument details use them.
  bool remoteSchema = false;
  // Lane E2-TLS1 (item 41): what only the owner is told about the tool, after its description (a literal, or null).
  const char* ownerNote = nullptr;
};

class ToolRegistry {
 public:
  // ---- ToolPolicy (dispatch-level allow/deny/gate) --------------------------
  // ENFORCEMENT, not visibility (the ESP-Claw lesson: hiding a tool from the
  // advertisement is not a security boundary - the dispatch path must refuse).
  // Every execution route funnels through dispatch() (direct calls AND
  // handleRpc's tools/call), so a Deny/Gated verdict here is authoritative: the
  // handler NEVER runs, and the caller gets a failed ToolResult carrying the
  // reason (never a throw). Default is Allow - with no table entry and no
  // resolver installed, behavior is byte-identical to the pre-policy registry.
  //
  // Two sources, checked in order:
  //   1. the static per-tool table (setPolicy) - fixed rules;
  //   2. the resolver hook (setPolicyResolver) - dynamic context (e.g. the
  //      device denies loop.create while a scheduled turn is running).
  // The first non-Allow verdict wins. This is the P7 autonomy-contract
  // substrate: Gated is reserved for a future owner-approval flow and today
  // refuses exactly like Deny (distinct kind kept so callers can tell them
  // apart when that flow lands).
  struct Verdict {
    enum Kind : uint8_t { Allow = 0, Deny = 1, Gated = 2 };
    Kind        kind = Allow;
    std::string reason;

    static Verdict allow() { return Verdict{}; }
    static Verdict deny(const std::string& r)  { return Verdict{Deny, r}; }
    static Verdict gated(const std::string& r) { return Verdict{Gated, r}; }
  };
  using PolicyResolver = std::function<Verdict(const std::string& name)>;

  // ---- access (who may call a tool) -----------------------------------------
  // The name-only policy above cannot say WHO is calling. The access resolver
  // can: it sees the call's name, arguments and Principal, and its Deny refuses
  // the call before the handler runs, on every route (the turn's tool loop, the
  // LAN endpoint, the test seams). The device installs the one rule table
  // (action_rules.h installActionRules); with none installed every caller is
  // allowed, byte-identical to the registry before it. A non-admin caller is
  // also not ADVERTISED a tool the resolver refuses it with no arguments
  // (toolSpecsFor), so a member is never offered what it cannot call.
  using AccessResolver = std::function<Verdict(const std::string& name, ArduinoJson::JsonObjectConst args,
                                               const Principal& who)>;
  void setAccessResolver(AccessResolver r) { access_ = std::move(r); }
  // The access verdict for one call (Allow with no resolver installed).
  Verdict accessFor(const std::string& name, ArduinoJson::JsonObjectConst args, const Principal& who) const;

  // Lane E2-CCH2: what engine 2's requests offer `who`. A chat's tools and system text stand ahead of the conversation in
  // the provider's cache, so they follow the caller alone, never the turn in flight (nobody writing it): that is judged
  // at the call, by the resolvers above. `rule`: may this caller ever call `name` (installActionRules installs it). None
  // installed: the resolvers' own verdict for a call with no arguments.
  using ListingRule = bool (*)(const std::string& name, const Principal& who);
  void setListingRule(ListingRule rule) { listing_ = rule; }
  // Registered, no router, its gate open, not admin-only for a non-admin, not off in the table, and the rule allows it.
  // `now`: by the resolvers instead, as `more` lists and reaches a tool in the turn in flight.
  bool offeredTo(const std::string& name, const Principal& who, bool now = false) const;

  // Lane E2-CURH. After a start, the tools of a connected app whose list is not read yet, by the names they had when it was read
  // last (`tools`, the server's own spelling; `server` is its slug). What stood there of this server goes. The index and `more` name them, for a call of one reads the
  // list first (plain/rails.h AppTool::away). They are not registered: has(), resolveName() and dispatch() know none of them.
  // removeByPrefix takes them out too, as the tools of that list are registered or its app is gone.
  void setUnread(const std::string& server, const std::vector<std::string>& tools);
  // Those of them `who` is offered (as offeredTo). None without a listing rule: a routine's fire reaches no app itself.
  std::vector<std::string> unreadFor(const Principal& who, bool now = false) const;

  // Set/replace the static verdict for one tool name (Allow removes the entry).
  void setPolicy(const std::string& name, Verdict v);
  void clearPolicies() { policies_.clear(); }
  // Install (or clear, with nullptr) the dynamic resolver.
  void setPolicyResolver(PolicyResolver r) { resolver_ = std::move(r); }
  // The effective verdict for a name: table first, then resolver, else Allow.
  Verdict policyFor(const std::string& name) const;

  // Register (or replace) a tool. schemaJson defaults to an empty object schema. `ownerNote` (a literal): words about the
  // owner's account ("Needs an OpenAI key."), which more's listing adds for him alone: in anybody else's chat they made a
  // model name the key as the reason of any failure.
  void add(const std::string& name, const std::string& description, ToolHandler handler, const std::string& schemaJson = "{}",
           const char* ownerNote = nullptr);
  // Mark an already-registered tool admin-only for ADVERTISEMENT purposes
  // (W14). Call it right after add(); an unknown name is a no-op, so a renamed
  // tool degrades to "advertised to everyone" (visible + still refused by its
  // handler) rather than silently vanishing from every prompt.
  void setAdminOnly(const std::string& name, bool v = true);
  bool isAdminOnly(const std::string& name) const;

  // ---- the registration spec's class (RB-N4) -------------------------------------
  // Declare a registered tool's class explicitly (a connector's remote tool, a test).
  // An unknown name is a no-op. Re-adding the tool keeps the declaration.
  void setClass(const std::string& name, const ToolClass& c);
  // The class the rails read: the declared one, else toolClassFor(name) (the table, or
  // the fail-closed default: group "connectors", taint External, effect Effect).
  ToolClass classOf(const std::string& name) const;
  // Mark a registered tool as a router. dispatch() then skips, for the router call
  // itself, the access check and the unknown-argument note: the router checks its own
  // arguments, and every tool it reaches is a full dispatch() with the same Principal
  // (policy, access with the real arguments, gate, handler). Policy and gates on the
  // router's own name still apply. An unknown name is a no-op.
  void setRouter(const std::string& name, bool v = true);
  bool isRouter(const std::string& name) const;
  void setRemoteSchema(const std::string& name, bool v = true);   // E2-OWN1, see Tool::remoteSchema
  bool remoteSchema(const std::string& name) const;
  const char* ownerNote(const std::string& name) const;   // "" when there is none
  // The registry name a caller's spelling stands for: the exact name, else the one
  // whose '.' folded to '_' matches (the head loop's spelling); "" when none, or when
  // two names fold to the same spelling.
  std::string resolveName(const std::string& spelled) const;

  bool has(const std::string& name) const;
  int  size() const { return (int)tools_.size(); }

  // Live availability gate (CUM-508). A tool whose prerequisite can appear or
  // vanish at runtime (a provider key) is registered ONCE, unconditionally, and
  // gated here: while `open()` is false it is left out of every listing
  // (manifest, toolSpecs, toolSpecsFor, MCP tools/list) and a call refuses with
  // `reason`; the moment it turns true the next listing carries the tool - no
  // re-registration, no restart. `open` is evaluated on every listing and call
  // (never cached). Keyed by name, independent of add() order; setting a gate
  // again replaces it, and a null `open` removes it. See tool_gates.h. `code`: the refusal's ToolResult::code
  // (kToolCodeAccount when the missing thing is a key of the owner's).
  void setGate(const std::string& name, std::function<bool()> open, const std::string& reason, const char* code = "");
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // The refusal of a gate that can be closed for more than one cause, asked at the call (lane E2-ABL1: no key, switched
  // off, paused, its price not told yet). A later setGate of the same tool drops it.
  void setGateLine(const std::string& name, std::function<std::string()> line);
#endif
  // What a closed gate with no reason of its own answers: "tool unavailable: <name>".
  static std::string unavailableText(const std::string& name);
  bool gateOpen(const std::string& name) const;   // true when ungated

  // ---- unknown-tool recovery (CUM-538) ---------------------------------------
  // A head model that calls a name which is not a tool used to get a bare
  // "unknown tool: <name>" and no way back: a Mistral head called the orch_turn
  // field `session_ops` and the connector `gcal` as tools, gave up, and promised
  // work it never queued. dispatch() now answers an unknown name with recovery
  // text, in this order:
  //   1. a field of the orch_turn reply (session_ops, mem_write, spawn, ...):
  //      say it is a reply field and how to use it (spawn-type fields also carry
  //      the real remaining spawn room);
  //   2. a configured connector (gcal, gmail, github, ...): say it runs inside
  //      sub-agent jobs on its provider and how to spawn one;
  //   3. anything else: "unknown tool: <name>" plus the callable tool names,
  //      bounded to kUnknownToolListMax bytes.
  // The device supplies the live facts through these nullable hooks; with none
  // installed case 2 never fires and case 1 omits the spawn room. Static strings
  // only: the text is built per call and freed with the ToolResult.
  struct UnknownToolHints {
    // Provider slug ("mistral") hosting an ENABLED configured connector whose
    // name/type/id matches `name`; "any" for a provider-agnostic one; "" = none.
    std::function<std::string(const std::string& name)> connectorProvider;
    // Sub-agents a turn may still start right now (the [SPAWN CAPACITY] number);
    // negative = unknown.
    std::function<int()> spawnRoom;
  };
  static constexpr size_t kUnknownToolListMax = 640;
  void setUnknownToolHints(UnknownToolHints h) { hints_ = std::move(h); }
  // The recovery text dispatch() returns for a name that is not a registered tool.
  std::string unknownToolText(const std::string& name, const Principal& who) const;
  // True when `name` (any of session_ops / session.ops / Session-Ops spellings) is
  // a field of the orch_turn reply or one of its retired aliases.
  static bool isTurnFieldName(const std::string& name);
  // The registry tool a reply-field alias stands for (mem_write -> memory.write,
  // the twin its recovery text offers); nullptr when `name` is no such alias or
  // the field has no tool twin. The engine uses it to refuse a mem_write call
  // on a turn that stores nothing, instead of offering the twin.
  static const char* turnFieldTool(const std::string& name);
  // True when `name` is a reply-field alias that STARTS sub-agents (session_ops,
  // spawn, session_spawn, spawn_agent in any spelling): the head called the
  // spawn field as a tool. The engine reads such a call's items as the turn's
  // session_ops (subagents F2) instead of losing them.
  static bool isSpawnFieldName(const std::string& name);

  // Remove a tool by exact name; also clears any static policy entry for it.
  // Returns true if a tool was removed. Used to retract dynamically-registered
  // tools (outbound MCP tools when a server is disabled or its approval is
  // revoked) so "advertised == callable" holds - a retracted tool must not
  // linger in the manifest.
  bool remove(const std::string& name);
  // Remove every tool whose name starts with `prefix` (e.g. "mcp.linear.") and
  // clear their policies. Returns the count removed. Order of the survivors is
  // preserved.
  int removeByPrefix(const std::string& prefix);

  // For the capability manifest (the tool summaries): stable order = add
  // order.
  std::vector<ToolInfo> manifest() const;

  // Argument names `name`'s handler reads that its schema does not offer the model.
  void alsoReads(const std::string& name, std::initializer_list<const char*> args);

  // A tool's full advertisement material (name + description + arguments JSON-Schema),
  // for building a provider function-`tools[]` array so the tool is genuinely CALLABLE
  // by the head model in a tool-use loop. Unlike manifest() (name+description only, the
  // read-only capability blurb), this carries the schema. Stable add order. Each
  // adapter wraps these into its own shape (Anthropic input_schema / OpenAI+Mistral
  // function.parameters).
  struct Spec {
    std::string name;
    std::string description;
    std::string schemaJson;   // JSON Schema for the arguments ("{}" if none)
  };
  std::vector<Spec> toolSpecs() const;
  // The specs THIS caller may actually call - admin-only tools are omitted for a
  // non-admin principal (W14). Use this on every advertisement path; the
  // unfiltered toolSpecs() above stays for the web/debug surfaces that
  // deliberately show the whole registry.
  std::vector<Spec> toolSpecsFor(const Principal& who) const;

  // Execute a tool by name with a JSON-object arguments view. Unknown name -> a
  // failed ToolResult (never throws).
  // `who` identifies the caller (see Principal). Every execution route carries
  // it - direct dispatch AND handleRpc's tools/call - so a handler can always
  // scope its data access without consulting ambient state.
  ToolResult dispatch(const std::string& name, ArduinoJson::JsonObjectConst args,
                      const Principal& who) const;

  // E2-OWN1 (B1b): when set, a call whose argument has another JSON type than the tool's schema declares is
  // refused before its handler, answered with text(argument, declared type, declared description); a null
  // argument counts as absent. Engine 2 sets it (plain::registerMore); unset, dispatch is as before.
  using ArgTypeText =
      std::function<std::string(const std::string& arg, const std::string& type, const std::string& description)>;
  void setArgTypeText(ArgTypeText f) { argTypeText_ = std::move(f); }
  // What dispatch answers a call whose arguments have another type than the tool declares ("": they fit).
  std::string wrongArgs(const std::string& name, ArduinoJson::JsonObjectConst args) const;

  // ---- MCP JSON-RPC 2.0 endpoint ----
  // Handle one JSON-RPC request string and return the response string. Supports:
  //   "tools/list"  -> { tools: [{name, description, inputSchema}] }
  //   "tools/call"  -> params {name, arguments} -> { content:[{type:"text",
  //                    text}], isError } (MCP call result; a failed ToolResult
  //                    maps to isError=true with the error text)
  //   "ping"        -> {}
  // Errors: parse error -> -32700; not an object / bad request -> -32600;
  // unknown method -> -32601. A request with no "id" is a notification and
  // returns "" (no response), per JSON-RPC.
  std::string handleRpc(const std::string& requestJson, const Principal& who) const;

 private:
  const Tool* find(const std::string& name) const;
  std::vector<Tool> tools_;

  struct PolicyEntry { std::string name; Verdict verdict; };
  std::vector<PolicyEntry> policies_;
  PolicyResolver           resolver_;
  AccessResolver           access_;
  ListingRule              listing_ = nullptr;
  std::string              unread_;   // setUnread: a name a line, in one piece of memory
  bool mayOffer(const std::string& name, const Principal& who, bool now) const;

  struct GateEntry {
    std::string name;
    std::function<bool()> open;
    std::string reason;
    const char* code;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    std::function<std::string()> line = nullptr;   // setGateLine
#endif
  };
  std::vector<GateEntry> gates_;
  const GateEntry* gateFor(const std::string& name) const;

  UnknownToolHints hints_;
  ArgTypeText argTypeText_;
  std::string callableNamesText(const std::string& name, const Principal& who) const;
};

}  // namespace orch
}  // namespace nimbus
