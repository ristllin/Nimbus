#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/harness/plain/chat_skills.h"   // kContextSkillsRoom (E2-OWN1)
#include "nimbus/harness/plain/connectors.h"   // ConnectorFacts (lane E2-C2)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/tx/budget.h"   // kSystemCeiling, kContextSkillsRoom (E2-OWN1)
#include "nimbus/orch/tx/rules.h"   // BoundTools (E2-FIX5)

namespace nimbus {
namespace orch {
class ToolRegistry;
}  // namespace orch
}  // namespace nimbus

// plain/request.h - request composition (PRD section 4): the system text in its three
// cache blocks and the always-on tool manifest (at most 14 tools in 10,240 B, fixed
// order, descriptions at most 240 B). Notes, the recent-files list and the system text
// are fixed for the turn. Every model-facing string lives in plain/texts.h (lane RB-E2).
//
// Seam declared by lane RB-B0a; the bodies (plain_request.cpp) are lane RB-E2's.
namespace agent {
namespace plain {

inline constexpr size_t kMaxAlwaysOnTools = 14;
// Lane E2-C2 (ruling 153 item 2): connector_tools and connector_call sit in the owner's list beside the 14 while
// a key's registry holds an account; they never take one of the 14 places.
inline constexpr size_t kConnectorToolSlots = 2;
inline constexpr size_t kToolDescriptionMax = 240;
inline constexpr size_t kCoreCeiling = 3072;        // core, including the 512 B tools index
inline constexpr size_t kSkillsIndexCeiling = 1024;
inline constexpr size_t kPinnedNotesCeiling = 4096;
// E2-OWN1 (B3): skills marked to ride every message (inject: context) get their own 4,096 B, beside the pinned notes,
// as the released engine gave its attached skills (v5.2.1 skill_attach.h kSkillAttachCap): whole skills only.
inline constexpr size_t kContextSkillsCeiling = kContextSkillsRoom;

inline constexpr size_t kToolsBytesCeiling = 10240;  // the tools array, rendered (toolsBytes)
inline constexpr size_t kSystemBytesCeiling = 12288;  // core + skills index + pinned notes + context skills
// One ceiling (review skills-1): the transcript budget's system part and the context skills' room together.
static_assert(kSystemBytesCeiling == nimbus::orch::tx::kSystemCeiling + nimbus::orch::tx::kContextSkillsRoom,
              "the system ceiling is tx::budget's");
static_assert(kContextSkillsCeiling == nimbus::orch::tx::kContextSkillsRoom, "one context room");
inline constexpr uint32_t kWriteContentMax = 12000;  // write_file content on a 120 s host
inline constexpr uint32_t kWriteContentMaxShort = 4096;  // on a 60 s host
inline constexpr size_t kTimeZoneMax = 48;           // longer names are clipped
inline constexpr size_t kModelNameMax = 64;
inline constexpr size_t kConnectorNamesMax = 240;   // E2-Z32: the connector names after more's description
// E2-Z6 G05: the owner's directive, at most nimbus::orch::kMemDirectiveMax bytes, on its own allowance beside
// kSystemBytesCeiling (ruling 130 item 2: it never squeezes the pinned notes).
inline constexpr size_t kDirectiveMax = 1500;
// E2-Z6 G04: the open-questions band (5 items of 160 B with their marks), its own allowance as the directive's.
inline constexpr size_t kOpenQuestionsMax = 1024;

// Everything composition reads. The same facts give the same bytes (byte-stable): no
// clock, no turn number, no attempt, nothing random is read. No fact names a use case:
// every device and person gets the one fixed pack (ruling 41).
struct RequestFacts {
  const TurnCtx* turn = nullptr;   // reads turn->model and turn->who only
  const nimbus::orch::ToolRegistry* reg = nullptr;  // the registered tools (with `more`)
  std::string directive;       // the owner's directive as shown (effectiveDirective); "" = none (G05)
  std::string pinnedNotes;     // the person's pinned notes, one 'key: value' per line
  std::string openQuestions;   // the owner's open questions (OpenQuestions::renderBlock); "" = none (G04)
  std::string skillsIndex;     // one line per approved skill, newest used first
  std::string contextSkills;   // the context skills that ride, whole, in their own room (E2-OWN1; chat_skills.h)
  std::string digestBlock;     // tx::digestBlock
  std::string recentFiles;     // tx::recentFilesList
  std::vector<std::string> toolServersWaiting;   // the owner's tool servers not yet approved (owner's turn only)
  std::string notHere;   // what the assistant cannot do here now and what would change it (owner's turn only; E2-HAB1)
  // E2-Z32: the catalog connectors not set up (orch::connectorSetups' ids), named after more's description on the
  // owner's turns; it changes only when the connector set or the keys change, so the cached part stays stable.
  std::vector<std::string> connectorsToAdd;
  // Lane E2-C2: what the device knows of connectors (the last finished sweep and the working hand-entered cards),
  // for the line after more's description and the two connector tools; in the owner's chats only (lane E2-CCH2).
  ConnectorFacts connectors;
  std::string timeZone;        // IANA name ("Europe/London"); "" when not set
  std::string version;         // lane E2-KNOW1: the running firmware's version; "" when not given
  // E2-Z6 G52: the Voice replies setting (Unknown: not told, no sentence).
  enum class Voice : uint8_t { Unknown = 0, Off, On };
  Voice voice = Voice::Unknown;
  bool admin = false;          // the person is the owner
  bool shortHost = false;      // the head host answers within 60 s (write_file 4,096 B)
};

// The three system blocks: core (identity ... tools index, at most kCoreCeiling), notes
// (the owner's directive under kOwnerPrefs, at most kDirectiveMax on its own allowance, then the skills index, at most kSkillsIndexCeiling, then pinned notes, at most
// kPinnedNotesCeiling, clipped at whole lines so core + notes <= kSystemBytesCeiling, then the owner's open
// questions, at most kOpenQuestionsMax on their own allowance),
// digests (digest block and recent files, as given). InvalidArgument without turn,
// turn->who or reg; TooLarge if the core would pass its ceiling, or when an allocation is
// refused (ruling 30: `out` is left empty, never part of a request).
Status composeSystem(const RequestFacts& facts, SystemBlocks& out);
// The tools array for this person and head, in the fixed order of
// texts::tool_descriptions::kTools: slots 1-11, calc, agent_start, then more. A tool is
// listed only when it is registered and the caller may call it. It never changes inside a
// turn. InvalidArgument without turn, turn->who or reg; TooLarge over 14 tools or
// kToolsBytesCeiling, or when an allocation is refused (`out` is left empty: no partial
// array is ever sent).
Status toolManifest(const RequestFacts& facts, std::vector<ToolSpec>& out);
// Lane E2-FIX5: the tools a stub, an omission line or an import note may name: `search` and `view`
// when the registry holds a tool of that name (none without a registry).
nimbus::orch::tx::BoundTools boundTools(const nimbus::orch::ToolRegistry* reg);

// The declaration of an always-on tool (description and schema as the manifest shows
// them) or of a tool declared here for its group behind more (kBehindMore), or nullptr. A
// binding registers its tool with these bytes:
//   reg.add(d->name, d->description, handler, plain::declSchema(*d, shortHost));
const texts::tool_descriptions::ToolDecl* toolDecl(const std::string& name);
// A declaration's schema, with write_file's content cap for this host.
std::string declSchema(const texts::tool_descriptions::ToolDecl& d, bool shortHost);
// The tools array as the request carries it ([{"name","description","input_schema"}]):
// the figure the 10,240 B ceiling is measured on.
size_t toolsBytes(const std::vector<ToolSpec>& tools);
// Tool names a text mentions that this caller cannot call: a known tool name (the
// class table, the registry) standing as a word, or any name written as a call
// ("name("), that is neither in `tools` nor reachable through `more`. Empty: every
// tool-like name in the text is callable.
std::vector<std::string> uncallableNames(const std::string& text, const std::vector<ToolSpec>& tools,
                                         const nimbus::orch::ToolRegistry& reg,
                                         const nimbus::orch::Principal& who);

}  // namespace plain
}  // namespace agent
