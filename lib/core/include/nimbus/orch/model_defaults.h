#pragma once
#include <cstdint>
#include <string>

// model_defaults - the ONE role-default table: which model each role runs on when the
// owner has not picked one (owner requirement, 21 Oct 2026: defensive defaults for new
// users). Portable (NO Arduino), host-tested in test/test_model_defaults over every row.
//
// Roles:
//   Head        the assistant itself (owner turns, sub-agent synthesis);
//   Sub         sub-agents (spawned helpers);
//   Caption     the fallback image captioner;
//   Background  routines, wakeups, reminders and the nightly dream (scheduled turns
//               nobody is waiting on), which also run with a low effort cap.
//
// Ruling R7 (21 Oct): defaults are picked by PRICE CLASS from the device's model
// catalog. Each row names its class (the built-in price-table families it may come
// from, model_price_defaults.h) and a named fallback: the release-time pick from the
// recorded provider catalogs (test/support/fixtures/models_2026-10). The shape:
//   anthropic  Head claude-sonnet-5-5 (the sonnet class; never opus or fable; the earlier
//              engine's is claude-sonnet-5), Sub / Caption / Background claude-haiku-5-5;
//   openai     Head in the mini class, the rest in the nano class (the current
//              catalog prices these as gpt-5.6-luna and gpt-6-luna);
//   mistral    Head mistral-large-4-0 (Large 4 only, never Large 3; the id Lumi runs; owner ruling 104), the rest mistral-small-latest;
//   zai        Head glm-5.3, the rest glm-5.3-flash;
//   cumulo     Head unchanged (the router's default; the cloud meters it), the rest
//              the router's cheapest tier.
// A custom endpoint has no row: its one model is whatever the owner configured.

namespace nimbus {
namespace orch {

enum class DefaultRole : uint8_t { Head = 0, Sub, Caption, Background };
inline constexpr int kDefaultRoleCount = 4;
const char* defaultRoleSlug(DefaultRole r);   // "head" | "sub" | "caption" | "background"

struct RoleDefault {
  const char* slot;       // provider slot
  DefaultRole   role;
  const char* tier;       // the price class in plain words ("standard", "cheapest")
  const char* families;   // the class: '|'-separated price-table families, each also
                          // holding its later versions ("claude-sonnet" -> "-5", "-5-5")
  const char* fallback;   // the named fallback (priced; in the recorded catalog)
  // Exempt from the price ceiling (kDefaultPriceCeiling): the router's own default, which is
  // also its ladder's always-valid fallback on both engines (CUMULO_MODEL) and is metered by
  // the cloud. The one exemption; a row is never exempt otherwise.
  bool routerDefault = false;
};

inline constexpr RoleDefault kRoleDefaults[] = {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    {"anthropic", DefaultRole::Head, "standard", "claude-sonnet", "claude-sonnet-5-5"},
#else   // the earlier engine keeps its default (agent_config.h ANT_MODEL names the same)
    {"anthropic", DefaultRole::Head, "standard", "claude-sonnet", "claude-sonnet-5"},
#endif
    {"anthropic", DefaultRole::Sub, "cheapest", "claude-haiku", "claude-haiku-5-5"},
    {"anthropic", DefaultRole::Caption, "cheapest", "claude-haiku", "claude-haiku-5-5"},
    {"anthropic", DefaultRole::Background, "cheapest", "claude-haiku", "claude-haiku-5-5"},
    {"openai", DefaultRole::Head, "mini", "gpt-5.6-luna", "gpt-5.6-luna"},
    {"openai", DefaultRole::Sub, "nano", "gpt-6-luna", "gpt-6-luna"},
    {"openai", DefaultRole::Caption, "nano", "gpt-6-luna", "gpt-6-luna"},
    {"openai", DefaultRole::Background, "nano", "gpt-6-luna", "gpt-6-luna"},
    {"mistral", DefaultRole::Head, "standard", "mistral-large-4", "mistral-large-4-0"},
    {"mistral", DefaultRole::Sub, "cheapest", "mistral-small", "mistral-small-latest"},
    {"mistral", DefaultRole::Caption, "cheapest", "mistral-small", "mistral-small-latest"},
    {"mistral", DefaultRole::Background, "cheapest", "mistral-small", "mistral-small-latest"},
    {"zai", DefaultRole::Head, "standard", "glm-5.3|glm-5.2", "glm-5.3"},
    {"zai", DefaultRole::Sub, "cheapest", "glm-5.3-flash", "glm-5.3-flash"},
    {"zai", DefaultRole::Caption, "cheapest", "glm-5.3-flash", "glm-5.3-flash"},
    {"zai", DefaultRole::Background, "cheapest", "glm-5.3-flash", "glm-5.3-flash"},
    {"cumulo", DefaultRole::Head, "standard", "gpt-5.6", "gpt-5.6", true},
    {"cumulo", DefaultRole::Sub, "cheapest", "gpt-5.6-luna|gpt-6-luna", "gpt-5.6-luna"},
    {"cumulo", DefaultRole::Caption, "cheapest", "gpt-5.6-luna|gpt-6-luna", "gpt-5.6-luna"},
    {"cumulo", DefaultRole::Background, "cheapest", "gpt-5.6-luna|gpt-6-luna", "gpt-5.6-luna"},
};
inline constexpr size_t kRoleDefaultCount = sizeof(kRoleDefaults) / sizeof(kRoleDefaults[0]);

// The row for (slot, role), or nullptr (custom, unknown slot).
const RoleDefault* roleDefaultRow(const char* slot, DefaultRole role);

// The rule every default keeps (lane E2-PRC1, owner 17 Dec: "default for a new device should be
// cheaper so maybe sonnet class (price wise)"): no default is priced above the Sonnet class
// (the cheapest claude-sonnet row, input plus output per 1M tokens), and no other role's
// default is dearer than its provider's head default. A catalog member over either bound is
// never picked; the table's fallbacks keep it (test_model_defaults). Changing the rule is
// this one line (kDefaultPriceClass) and the pick follows.
inline constexpr const char* kDefaultPriceClass = "claude-sonnet";
// The ceiling in micro-USD per 1M (input plus output): the cheapest row of that class.
uint64_t defaultPriceCeiling();
// The list price a default is ranked and bounded by (the one lookup's built-in layer, input
// plus output); UINT64_MAX for a model with no row of its own.
uint64_t defaultListPrice(const char* slot, const char* model);
// The most a row's default may cost (the ceiling, none for the exempt router default; for any role
// but the head also its provider's head pick from `catalogCsv`), and the cheapest member of the row's
// class in `catalogCsv` within `bound` (on a tie the named fallback, then a model head_qual.h does not hold on
// engine 2, then the earlier item; the fallback when none is).
uint64_t defaultPriceBound(const RoleDefault& row, const std::string& catalogCsv);
std::string pickInClass(const RoleDefault& row, const std::string& catalogCsv, uint64_t bound);

// Whether `model` belongs to the row's price class: its built-in price row (the
// money-safe matching rule of model_price_defaults.h, a Cumulo id read through its
// upstream) is one of the row's families or a version of one. An unpriced id is in no
// class.
bool inPriceClass(const RoleDefault& row, const char* model);

// The default model for (slot, role) given the provider's catalog (`catalogCsv`, the
// effective choice list) and whether that list was harvested from the provider (a
// never-verified provider's cold-start list is the release-time pick itself, so it
// answers the named fallback). From a harvested list: the cheapest priced member of
// the class (input plus output price per 1M tokens), the named fallback winning a tie;
// the named fallback when no member is listed. "" for a slot with no row.
std::string roleDefaultModel(const char* slot, DefaultRole role, const std::string& catalogCsv,
                             bool harvested);

// Lane E2-MDL1 (engine 2): a named default stays while the provider still offers it, whatever else it releases. The
// short list holds eight models, so two releases can push the default off it while the provider serves it as before.
// For each role, until when the provider's whole stored list offers the named fallback (its own row or an alias of a
// live one): 0 = not listed, UINT32_MAX = no end announced, else its retire date. The device reads it once per stored
// list and keeps it beside the list's header (the default is read on hot paths).
struct NamedDefaults {
  uint32_t until[kDefaultRoleCount] = {};
};
NamedDefaults namedDefaults(const char* slot, const std::string& storeText);
// The default model with that rule: the named fallback while it is offered (`now` unix seconds, 0 = clock unset: no
// date applies), else roleDefaultModel's pick.
std::string keptRoleDefault(const char* slot, DefaultRole role, const std::string& catalogCsv, bool harvested,
                            const NamedDefaults& named, uint32_t now);

// ---- the turn in flight ---------------------------------------------------------
// The role the current task's turn runs under. Thread-local: the device runs one turn
// at a time on its turn task, and a web request answered on another task meanwhile
// reads the owner's configured models, never the background turn's.
enum class TurnRole : uint8_t { Owner = 0, Background };
TurnRole currentTurnRole();

// Marks the calling task's turn as background for its lifetime (scheduled turns).
class BackgroundTurnScope {
 public:
  BackgroundTurnScope();
  ~BackgroundTurnScope();
  BackgroundTurnScope(const BackgroundTurnScope&) = delete;
  BackgroundTurnScope& operator=(const BackgroundTurnScope&) = delete;

 private:
  TurnRole prev_;
};

}  // namespace orch
}  // namespace nimbus
