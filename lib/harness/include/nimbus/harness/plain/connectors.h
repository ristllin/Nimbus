#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

#include <ArduinoJson.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/http.h"   // HeaderList
#include "nimbus/harness/plain/helper_files.h"   // HelperNamed
#include "nimbus/harness/plain/turn.h"
#include "nimbus/harness/skill_store.h"   // SkillMeta
#include "nimbus/orch/connector_registry.h"
#include "nimbus/orch/connectors_wire.h"   // ConnectorInfo
#include "nimbus/orch/tool_registry.h"     // ToolHandler
#include "nimbus/orch/tx/search.h"         // PaceFn (lane E2-Z72)

// plain/connectors.h - lane E2-C2 (rulings 152 and 153): the head knows every connector its keys reach and can
// read through the ones a key found, whichever provider the head is.
//
// THE LINE (connectorLine): one stable line after `more`'s description, in every turn of the owner's chats, naming
// the connectors found from the Mistral key (name, its accounts' labels) and the working hand-entered cards (name,
// provider), each with the way to reach it. It is built from ConnectorFacts, which the host makes from the LAST
// FINISHED sweep (never from a sweep in progress) and the cards: no state of an account, no count of tools, no
// time, so its bytes change only when the registry's connectors and accounts or the cards change. The found and
// card entries share kConnectorLineMax bytes, with a true count of what did not fit.
//
// THE TOOLS (ConnectorTools): connector_tools lists a found connector's accounts and tools (it reads the provider's
// tools answer streamed and stores each tool's read-only mark in the registry); connector_call runs one read-only
// tool for one account through the provider's direct call (POST /v1/connectors/<name>/tools/<tool>/call) and
// returns its answer in the same turn, fenced as outside content, bounded, never held whole. Refusals, in order:
// (a) not the owner's own turn; (b) unknown connector or account, or a registry of another key; (c) a tool the
// provider does not mark read-only, or tools never read; (d) a head of another provider without the owner's
// consent; (e) the monthly spend ceiling or the provider's monthly limit; then the request.
namespace agent {
namespace plain {

inline constexpr char kConnectorToolsName[] = "connector_tools";
inline constexpr char kConnectorCallName[] = "connector_call";
inline constexpr char kConnectorProvider[] = "mistral";   // the one provider whose key tells its connectors

// The line's changing part (entries). Lane E2-C6: 8 connectors with 3 accounts each, labels and names of 27
// characters, take 1,616 B; 600 held 2 of them.
inline constexpr size_t kConnectorLineMax = 1664;
inline constexpr size_t kConnectorLabelMax = 48;        // one account label
inline constexpr uint32_t kConnectorCallDeadlineMs = 20000;   // one call or listing, TLS included
inline constexpr uint32_t kConnectorPaceGapMs = 250;     // the most time between two paces while reading
inline constexpr size_t kConnectorResultMax = 12000;    // a call's answer text shown to the head
inline constexpr size_t kConnectorErrorMax = 512;       // a provider's error text shown to the head
inline constexpr size_t kConnectorArgsMax = 4096;       // a call's arguments object, serialized
inline constexpr size_t kConnectorDescMax = 160;        // a tool's description in the list
inline constexpr size_t kConnectorParamDescMax = 200;   // a parameter's description (one tool)
inline constexpr size_t kConnectorListMax = 8000;       // connector_tools' answer
inline constexpr size_t kConnectorParamsMax = 24;       // parameters shown for one tool

// ---- the line ---------------------------------------------------------------------------------------
enum class FoundState : uint8_t {
  NoKey = 0,    // no Mistral key: nothing about found connectors is said
  NotRun,       // a key, no sweep has run under it yet
  Running,      // a sweep under this key is running and none has finished
  KeyRefused,   // the last sweep stopped: Mistral refused the key
  KeyChanged,   // what is known was found under another key
  Finished,     // a sweep finished: `found` is what it found (empty: no line part at all)
};
struct FoundConnector {
  std::string name;
  std::vector<std::string> labels;   // accountLabel of each account
  std::vector<std::string> names;    // lane E2-C6: the name connector_call takes for each (safeName of its cred)
};
struct HandCard {
  std::string name;
  std::string provider;
};
struct ConnectorFacts {
  FoundState state = FoundState::NoKey;
  std::vector<FoundConnector> found;   // connectors with at least one account, in the registry's order
  std::vector<HandCard> cards;         // working hand-entered cards (enabled, credential and key present)
  std::vector<std::string> refused;    // switched on, and the service refused the sign-in or token (refusedApps)
  bool hasAccount() const;
};
// The label the line and the page show for an account: its title, else its credential name; one line, no
// control bytes, quotes made single (it can never close the line's quotes), at most kConnectorLabelMax bytes.
std::string accountLabel(const nimbus::orch::DiscoveredAccount& a);
// A name a model reads outside a fence (connector, tool, parameter, provider): [A-Za-z0-9_.-] only, at most 48.
std::string safeName(const std::string& s);
// The facts of a registry (a finished snapshot) in `state`; a card whose name a found connector has is left out
// (named once).
ConnectorFacts connectorFacts(const nimbus::orch::ConnectorRegistry* finished, FoundState state,
                              std::vector<HandCard> cards);
// The hand-entered cards whose tools a helper really gets (lane E2-SUB1, helpersAt): enabled, not a provider's own tool, with a
// provider that has a key (`keyed`) and takes it. A card for any provider is named with the first of those.
std::vector<HandCard> workingCards(const std::vector<nimbus::orch::ConnectorInfo>& list,
                                   const std::function<bool(const std::string& provider)>& keyed);
// The names of the apps in use whose service refused the sign-in or token (lane E2-CURB, ConnectorInfo::auth 0).
std::vector<std::string> refusedApps(const std::vector<nimbus::orch::ConnectorInfo>& list);
// The providers whose helper gets a card's tools, as attachOpenAIWire, attachMistralWire and attachAnthropicWire put them into its
// request; a Claude helper takes no server with a token or a sign-in (anthropic.cpp fitMcpServers, CUM-519). "openai,anthropic".
std::string helpersAt(const nimbus::orch::ConnectorInfo& c);
// What `name` stands for in a start: a card of `cards`, a skill (`skill`: its facts, null when none is saved), or a connector
// that was `found` from the key and is no card.
HelperNamed helperNamed(const std::string& name, const std::vector<nimbus::orch::ConnectorInfo>& cards, const SkillMeta* skill,
                        const std::vector<FoundConnector>& found);
// The line ("" when nothing is to be said). toolsOffered: connector_tools and connector_call are in this turn's
// list; cardsReachable: agent_start is.
std::string connectorLine(const ConnectorFacts& f, bool toolsOffered, bool cardsReachable);
// The state a host's registry is in, from its fields: `current` the registry now, `finished` the snapshot of the
// last finished sweep (null none), `keyTag` the key stored now ("" none).
FoundState foundState(const nimbus::orch::ConnectorRegistry& current, const nimbus::orch::ConnectorRegistry* finished,
                      const std::string& keyTag);

// ---- the request --------------------------------------------------------------------------------------
// One HTTPS request to the provider, streamed. open() connects and sends the request (at most until
// `deadlineMs` on nowMs's clock); read() gives the raw answer, head and body, >0 bytes, 0 nothing yet, <0 closed
// and drained; close() ends it on every path that opened it. pace() yields the task one tick (the E2-Z72 rule:
// after the request is sent and at the chunk boundaries of the read, never 4 s without one). idle() waits a
// moment between empty reads.
// open()'s outcome: the request was sent, no work slot (the connection stayed busy), or no connection.
enum class ConnectorOpen : uint8_t { Sent = 0, Busy, NoConnect };
struct ConnectorIo {
  std::function<ConnectorOpen(const std::string& method, const std::string& path, const std::string& body,
                              uint32_t deadlineMs)>
      open;
  std::function<int(char* dst, size_t want)> read;
  std::function<void()> close;
  std::function<uint32_t()> nowMs;
  std::function<void()> idle;
  nimbus::orch::tx::PaceFn pace = nullptr;   // lane E2-Z72's pace hook (EngineDeps::pace); null: none
};

// One request to the provider: method, path (with its query) and body ("" none), with the most time its answer may
// take and the most bytes of it read (lane E2-C6: a check's answer is scanned, never kept, so it reads further).
constexpr uint32_t kDiscoveryReadMs = 25000;
constexpr size_t kDiscoveryReadMax = 512 * 1024;
// A check's call is read to its end within kCheckReadMs, with no byte bound (only its status and its error mark
// are kept; a calendar's events list answered 592,524 B on 12 Dec): past the time it ends with no verdict, said so.
constexpr uint32_t kCheckReadMs = 30000;
constexpr size_t kCheckReadMax = 0;
struct ConnectorRequest {
  std::string method, path, body;
  uint32_t readMs = kDiscoveryReadMs;
  size_t maxBytes = kDiscoveryReadMax;
};

struct ConnectorToolDeps {
  // A copy of the registry now, true only when it belongs to the key stored now (false: none, or another key's).
  std::function<bool(nimbus::orch::ConnectorRegistry& out)> snapshot;
  // Change the registry (marks, an account's state, the stale mark) under its lock; the host persists it.
  std::function<void(const std::function<void(nimbus::orch::ConnectorRegistry&)>&)> update;
  std::function<void()> requestSweep;                        // a 404: look again (null: none)
  std::function<bool(const std::string& provider)> overBudget;   // the provider's own monthly limit (null: none)
  std::function<void(const HeaderList& rateHeaders)> noteHeaders;   // x-ratelimit-* of an answer (null: none)
  std::function<void(const std::string& line)> log;          // counts and statuses only, never content
  ConnectorIo io;
};

// What one streamed call answer came to (host tests read it).
struct CallAnswer {
  int status = 0;
  bool whole = false;      // the body arrived and parsed to its end
  bool isError = false;    // metadata.mcp_meta.isError
  std::string text;        // what the head reads (bounded)
  size_t leftOut = 0;      // bytes of text not shown
  size_t peakHeld = 0;     // the most answer bytes held at once while reading
  HeaderList rateHeaders;  // x-ratelimit-* and retry-after
};

class ConnectorTools {
 public:
  explicit ConnectorTools(ConnectorToolDeps d) : d_(std::move(d)) {}
  // True when `call` is connector_tools or connector_call; `out` is its answer.
  bool answer(const ToolCall& call, const TurnCtx& turn, ToolOutput& out);
  // The owner's own turn: an owner (connectorGrantFor Owner), a person trigger, and the calling task's grant.
  static bool ownerTurn(const TurnCtx& turn);
  // The last call's answer (host tests).
  const CallAnswer& last() const { return last_; }

 private:
  // What one request came to: the status (0 none), whether the answer arrived whole, the deadline passed, and the
  // rate-limit headers.
  struct Sent {
    int status = 0;
    bool whole = false;
    bool timedOut = false;
    bool noConnect = false;   // no connection to the provider (DNS, connect, TLS), not a busy slot
    HeaderList rate;
  };
  void listTools(const ToolCall& call, ToolOutput& out);
  void callTool(const ToolCall& call, const TurnCtx& turn, ToolOutput& out);
  // (b) the connector in a registry of the key stored now (`reg` is filled); null with `out` refused.
  const nimbus::orch::DiscoveredConnector* resolve(const std::string& name, nimbus::orch::ConnectorRegistry& reg,
                                                   ToolOutput& out);
  // (c) to (f): the tool's mark, the consent (mayGo: the head is the connector's provider, or the owner's switch
  // is on), money, the arguments; "" when the call may go (`argJson` set), else the refusal's reason.
  std::string admitted(const nimbus::orch::DiscoveredConnector& c, const std::string& tool, bool mayGo,
                       ArduinoJson::JsonVariantConst given, std::string& argJson);
  // The provider's answer as the head reads it: its shown text (bounded), the bytes left out, or its tool error.
  void answered(bool isError, const std::string& shown, size_t leftOut, const std::string& conn, const std::string& cred,
                ToolOutput& out);
  Sent exchange(const ConnectorRequest& q, const std::function<void(const char*, size_t)>& onBody);
  void log(const Sent& s, const std::string& line);
  // Lane E2-Z79 (one writer rule): whoever sets an account's state sets its end (DiscoveredAccount::end).
  void setAccount(const std::string& conn, const std::string& cred, nimbus::orch::AccountState st, uint16_t end);
  void failed(const Sent& s, const std::string& errBody, const std::string& conn, const std::string& cred,
              ToolOutput& out);
  ConnectorToolDeps d_;
  CallAnswer last_;
};

// ---- the discovery sweep's extra requests (lane E2-C2; ruling 153 items 1 and 5) ------------------------------
// One request a pass, asked before the sweep's own (the device's verify task and the daemon's engine thread send
// them as they send the sweep's: the TLS slot taken for that request only):
//   - at a sweep's start, GET /v1/whoami: the key's organization and workspace names (section D; free). A refusal
//     or an unknown shape leaves both names empty and the sweep goes on;
//   - the page's check of one account (owner only, never at boot, never by itself): its connector's tools first
//     when they were never read, then ONE read-only tool that takes no required argument (checkTool), called with
//     no arguments. Only the answer's error mark is read (and a refusal's text, bounded): "answers" or "tool error".
class DiscoveryExtras {
 public:
  using Request = ConnectorRequest;
  void sweepStarted() { whoami_ = true; }
  // Queue the check of `cred` on `connector`; false (nothing queued) when the registry has no such account.
  bool askCheck(nimbus::orch::ConnectorRegistry& r, const std::string& connector, const std::string& cred);
  bool pending() const { return whoami_ || !checks_.empty(); }
  // The request to send now; false when none (a check whose connector has no such tool is dropped here).
  bool next(nimbus::orch::ConnectorRegistry& r, Request& out);
  void begin();
  void feed(const char* p, size_t n);
  // The answer's HTTP status (0: none) and whether its body arrived whole; the registry learns what it said.
  void finish(int status, bool complete, nimbus::orch::ConnectorRegistry& r);
  // The account the page asked about is being checked (connector, cred), for the page's "checking" line.
  bool checking(const std::string& connector, const std::string& cred) const;

 private:
  enum class Kind : uint8_t { None, Whoami, Tools, Check };
  struct Ask {
    std::string connector, cred;
  };
  void dropCheck(nimbus::orch::ConnectorRegistry& r);   // the front ask ends; its account's flag clears
  // Lane E2-C6: every ask of `connector` ends (they share its one tools read); `miss` (DiscoveredAccount::miss) says
  // why none gave a verdict, 0 when that is not a miss (nothing to run).
  void endChecks(nimbus::orch::ConnectorRegistry& r, const std::string& connector, uint16_t miss);
  void endAsk(nimbus::orch::ConnectorRegistry& r, size_t i, uint16_t miss);
  struct Readers;
  void finishWhoami(Readers& rd, int status, bool complete, nimbus::orch::ConnectorRegistry& r);
  void finishTools(Readers& rd, int status, bool complete, nimbus::orch::ConnectorRegistry& r);
  bool whoami_ = false;
  std::vector<Ask> checks_;
  Kind cur_ = Kind::None;
  std::string tool_;
  std::shared_ptr<Readers> rd_;
};

// The two tools' registry handler: it refuses (they are answered through the turn, never by the LAN, a member or
// a call outside a turn).
nimbus::orch::ToolHandler connectorRegistryHandler();

// The provider's slug for a turn's head: what the turn uses now (a fall-back changes it), by its host only.
std::string turnHeadProvider(const TurnCtx& turn);
// Ruling 158 A1: whether a connector answer of `provider` may reach this turn's head: the head is that provider,
// or the owner's switch (`share`) is on. connector_call, view and search all ask this one rule.
bool connectorAnswerShown(const std::string& provider, const TurnCtx& turn,
                          const std::function<bool(const std::string& provider)>& share);

}  // namespace plain
}  // namespace agent
