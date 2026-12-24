#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// connector_registry - what a provider key was found to reach (ruling 152 items 3, 4, 5, 7, 11;
// lane E2-C1). Mistral is the one provider whose key alone tells its connectors (GET
// /v1/connectors) and the accounts connected to each (the user, workspace and organization
// credentials endpoints); OpenAI, Anthropic and Z.ai keys tell nothing, so their connectors stay
// the owner's hand-entered cards. The registry is DISCOVERED, never typed: the discovery job
// (connector_discovery.h) fills it one request at a time.
//
// Bound to the key that discovered it: the file carries the key's SHA-256 tag
// (mistralKeyTag, never the key), and a load under another key yields an empty registry.
// Stored as one small JSON file on the flash's /data partition (never NVS, never the card), so a
// device with no card keeps it; at most kRegistryMaxBytes.
//
// An account's state and handle are FIELDS this lane only reads and shows ("not checked" for
// every account); the read-only check that sets them comes with lane E2-C2.
namespace nimbus {
namespace orch {

constexpr size_t kRegMaxConnectors = 48;        // the owner's key lists 18 today
constexpr size_t kRegMaxAccountsPerConnector = 8;
constexpr size_t kRegMaxAccounts = 32;          // across every connector
constexpr size_t kRegMaxField = 64;             // bytes kept of a name, title or handle
constexpr size_t kRegMaxNote = 128;             // bytes kept of a provider's tool-error text
constexpr size_t kRegistryMaxBytes = 48 * 1024; // the file's worst case is about 45 KB (with tool marks)
// Lane E2-C2: what a later call needs to decide, per connector: each tool's name, the provider's read-only
// mark and whether it takes no required argument (the page's check). Descriptions and schemas are not kept:
// they reach the head as connector_tools' result, in the conversation.
constexpr size_t kRegMaxToolsPerConnector = 24;  // read-only tools kept a connector (gmail lists 5, calendar 3)
constexpr size_t kRegMaxToolMarks = 96;          // read-only tools kept across every connector
constexpr size_t kRegMaxToolName = 48;
constexpr size_t kRegMaxOrgName = 64;            // a Mistral key's organization and workspace names (section D)

// ConnectorRegistry::stopped when Mistral refused the key (the discovery job's word; lane E2-C2 reads it).
constexpr char kStoppedKeyRefused[] = "key refused";

constexpr uint16_t kEndTools = 1000;   // lane E2-Z79: DiscoveredAccount::end for the connector's tools read

enum class AccountState : uint8_t { NotChecked = 0, Answers = 1, ToolError = 2 };
const char* accountStateWords(AccountState s);   // "not checked", "answers", "tool error"

struct DiscoveredAccount {
  std::string cred;     // the provider's credential name (Mistral's credentials_name)
  std::string title;    // the owner's label for it ("" when none)
  char scope = 'u';     // u user, w workspace, o organization
  bool isDefault = false;
  AccountState state = AccountState::NotChecked;
  std::string handle;   // the account's own address or id, once learned (lane E2-C2)
  std::string note;     // the provider's own text for a tool error, shown verbatim (lane E2-C2)
  bool checking = false;   // lane E2-C2: the page's Check is queued or running (served, never stored)
  // Lane E2-C6, E2-Z79: how the last Check ended, stored with the state it set (so the page's words for it live
  // exactly as long as that state: a restart keeps both, a new sweep keeps both, a changed key drops the registry):
  // 0 none stored (a file from before lane E2-Z79, or no check ended yet; a press keeps the last end until its own
  // result exists); 1 no whole answer came (a timeout, a dropped connection, a cut body); 200 with state answers or
  // tool error a verdict by the tool's mark (a Check, or the head's own call); 200 with state not checked a whole
  // answer with no result in it; any other status the call's own answer (401 and 403 set state tool error, the rest
  // leave not checked); kEndTools + status the connector's tools read answered that (a 401 or 403 there is that
  // connector's sign-in at the provider, ruling 178). One
  // writer rule: whoever sets the state sets the end.
  uint16_t end = 0;
};

struct ConnectorToolMark {
  std::string name;
  bool readOnly = false;   // the provider's annotations.readOnlyHint, true only when it says so
  bool noArgs = false;     // its input schema names no required property
};

struct DiscoveredConnector {
  std::string name;        // the provider's connector name (gmail, google_calendar)
  std::string id;          // the provider's id (a custom connector rides by it)
  std::string title;       // the provider's display name ("Gmail"), "" when none
  std::string protocol;    // mcp or http
  std::string visibility;  // shared_global, shared_org, shared_workspace, private
  bool checked = false;    // its accounts were read in the current sweep
  bool signedIn = false;   // Mistral's own is_authenticated on the list item (a hint, never a check)
  bool active = true;      // false when Mistral lists it as inactive: not usable (the single probe's rule)
  int tools = -1;          // tools the provider lists for it; -1 not fetched yet
  int readOnly = -1;       // of those, the ones it marks read-only; -1 not fetched yet
  std::vector<DiscoveredAccount> accounts;
  // Lane E2-C2 (ruling 158 A4): ONLY the tools the provider marks read-only, each name whole or not at all (a
  // name over kRegMaxToolName is never kept, so never callable); a call runs only on an exact name. marksRead:
  // the tools answer was read; marksCut: read-only tools the device does not hold (too long, or past a bound);
  // marksFull: the registry-wide bound left this connector short. stale when a call found
  // the connector or account gone (HTTP 404): the next sweep reads it again.
  std::vector<ConnectorToolMark> marks;
  bool marksCut = false;
  bool marksRead = false;
  bool marksFull = false;
  bool stale = false;
  const ConnectorToolMark* mark(const std::string& tool) const;
};

// Where a sweep stands. Persisted with the registry, so a restart resumes the credentials
// phase at the connector it reached (the list phase, a few requests, starts again).
enum class SweepPhase : uint8_t { Idle = 0, List = 1, Credentials = 2 };

struct ConnectorRegistry {
  std::string provider = "mistral";
  std::string keyTag;             // mistralKeyTag of the key that discovered it
  uint64_t refreshed = 0;         // epoch seconds of the last finished sweep (0 never)
  SweepPhase phase = SweepPhase::Idle;
  uint16_t at = 0;                // the connector the credentials phase reached
  std::string stopped;            // why the last sweep stopped early ("" it did not)
  bool cut = false;               // the last sweep found more than the bounds keep
  std::vector<DiscoveredConnector> connectors;
  // Lane E2-C2: the owner's consent that this provider's connector results may go to a head of another
  // provider (off by default; gone with the registry when the key changes or is removed).
  bool shareOtherHeads = false;
  // Lane E2-Z79: the provider gave this key an accepted answer (an HTTP 200 to any discovery request): the Models
  // page's "key accepted, models not checked" until a Verify result is stored. Stored with the registry, so a changed
  // or removed key (a new registry) clears it; a refusal never sets it.
  bool accepted = false;
  // The key's answer to the list, the credentials or whoami: a 200 sets `accepted`, a 401 (the key refused) clears
  // it, anything else leaves it. A connector's tools read only ever sets it (a 200): its 401 is that connector's
  // sign-in at the provider, not the key (ruling 178: the owner's valid key got one on 12 Dec).
  void noteKeyAnswer(int status) {
    if (status == 200) accepted = true;
    else if (status == 401) accepted = false;
  }
  // Lane E2-C2 section D: the key's organization and workspace names (GET /v1/whoami), "" unknown.
  std::string orgName;
  std::string workspaceName;

  bool empty() const { return connectors.empty() && refreshed == 0 && phase == SweepPhase::Idle; }
  size_t accountCount() const;
  size_t connectedCount() const;  // connectors with at least one account
  size_t checkedCount() const;
  const DiscoveredConnector* find(const std::string& name) const;
  DiscoveredConnector* find(const std::string& name);
  size_t markCount() const;
};

// Lane E2-C2: store a connector's tool marks within the bounds (kRegMaxToolsPerConnector, kRegMaxToolMarks
// across the registry); `listed` and `readOnlyListed` are what the provider listed in all. Sets marksCut when
// some were left out. False when the connector is not in the registry.
bool setToolMarks(ConnectorRegistry& r, const std::string& connector, const std::vector<ConnectorToolMark>& marks,
                  size_t listed, int readOnlyListed);
// The page's check: the first read-only tool that takes no required argument, "" when none (or never read).
std::string checkTool(const DiscoveredConnector& c);

// Clip to `max` bytes on a UTF-8 boundary, with tabs and line breaks turned to spaces (a title is
// shown on one line).
std::string regClip(const std::string& s, size_t max);

// The registry as JSON. forFile=false: the object GET /api/connectors serves under
// discovered.<provider> (no key, no tag). forFile=true: the stored file, which adds the key's tag
// and the credentials phase's position. At most kRegistryMaxBytes (past it the last connectors
// are left out).
std::string registryJson(const ConnectorRegistry& r, bool forFile);
// Lane E2-FBK1: the served list with the consent switch as the person put it (1 on, 2 off), while that waits to be stored;
// 0: nothing waits, unchanged.
std::string shareAsWished(std::string served, uint8_t wish);
// Parse a stored file. False (and `out` reset with `keyTag`) when the text is torn, foreign, too
// large, or was written under another key: a changed key empties the registry.
bool loadRegistry(const std::string& text, const std::string& keyTag, ConnectorRegistry& out);

}  // namespace orch
}  // namespace nimbus
