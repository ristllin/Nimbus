#include "nimbus/orch/model_defaults.h"

#include <cstring>

#include "nimbus/orch/head_qual.h"   // a tie never goes to a model held on engine 2
#include "nimbus/orch/model_choices.h"
#include "nimbus/orch/price_lookup.h"   // the one price lookup (E2-PRC1)

namespace nimbus {
namespace orch {

const char* defaultRoleSlug(DefaultRole r) {
  switch (r) {
    case DefaultRole::Head:       return "head";
    case DefaultRole::Sub:        return "sub";
    case DefaultRole::Caption:    return "caption";
    case DefaultRole::Background: return "background";
  }
  return "head";
}

const RoleDefault* roleDefaultRow(const char* slot, DefaultRole role) {
  if (!slot) return nullptr;
  for (const RoleDefault& r : kRoleDefaults)
    if (r.role == role && std::strcmp(r.slot, slot) == 0) return &r;
  return nullptr;
}

namespace {

// Whether the price row `family` is in one of the '|'-separated class items: the item
// itself, or the item plus a version ("claude-sonnet" holds "claude-sonnet-5-5", so a
// new version with a price row joins its class; "glm-5.3" never holds "glm-5.3-flash").
bool familyListed(const char* families, const char* family) {
  const size_t fl = std::strlen(family);
  for (const char* p = families; *p;) {
    const char* bar = std::strchr(p, '|');
    const size_t n = bar ? (size_t)(bar - p) : std::strlen(p);
    if (n <= fl && std::strncmp(p, family, n) == 0 &&
        (fl == n || (family[n] == '-' && family[n + 1] >= '0' && family[n + 1] <= '9')))
      return true;
    if (!bar) break;
    p = bar + 1;
  }
  return false;
}

}  // namespace

uint64_t defaultListPrice(const char* slot, const char* model) {
  if (!priceFamily(slot, model)) return UINT64_MAX;
  return rankPriceOf(priceFor(slot, model, PriceTiers{}));
}

uint64_t defaultPriceCeiling() {
  uint64_t best = UINT64_MAX;
  for (const RoleDefault& r : kRoleDefaults)
    if (std::strcmp(r.slot, "anthropic") == 0 && r.role == DefaultRole::Head) {
      const uint64_t c = defaultListPrice(r.slot, r.fallback);
      const char* fam = priceFamily(r.slot, r.fallback);
      if (fam && familyListed(kDefaultPriceClass, fam) && c < best) best = c;
    }
  return best;
}

// The most a role's default may cost: the Sonnet-class ceiling (none for the router's own
// default), and for any role but the head its provider's head default.
uint64_t defaultPriceBound(const RoleDefault& row, const std::string& catalogCsv) {
  const uint64_t bound = row.routerDefault ? UINT64_MAX : defaultPriceCeiling();
  const RoleDefault* head = row.role == DefaultRole::Head ? nullptr : roleDefaultRow(row.slot, DefaultRole::Head);
  if (!head) return bound;
  // The head's own pick (its bound is the ceiling alone: no recursion on the poll task's stack).
  const uint64_t headBound = head->routerDefault ? UINT64_MAX : defaultPriceCeiling();
  const uint64_t price = defaultListPrice(row.slot, pickInClass(*head, catalogCsv, headBound).c_str());
  return price < bound ? price : bound;
}

bool inPriceClass(const RoleDefault& row, const char* model) {
  const char* fam = priceFamily(row.slot, model);
  return fam && familyListed(row.families, fam);
}

// How a price tie is settled, lowest first: the named fallback, a proven or expected model, one held as unproven.
static int tieRank(const RoleDefault& row, const std::string& id) {
  if (id == row.fallback) return 0;
  return headqual::lookup(row.slot, id.c_str(), headqual::Line::E2).state == headqual::State::Held ? 2 : 1;
}

std::string pickInClass(const RoleDefault& row, const std::string& catalogCsv, uint64_t bound) {
  std::string best;
  uint64_t bestCost = UINT64_MAX;
  int bestRank = 0;
  size_t start = 0;
  while (start <= catalogCsv.size()) {
    size_t comma = catalogCsv.find(',', start);
    if (comma == std::string::npos) comma = catalogCsv.size();
    std::string id = catalogCsv.substr(start, comma - start);
    start = comma + 1;
    const size_t b = id.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) continue;
    id = id.substr(b, id.find_last_not_of(" \t\r\n") - b + 1);
    if (!inPriceClass(row, id.c_str())) continue;
    const uint64_t cost = defaultListPrice(row.slot, id.c_str());
    if (cost > bound) continue;
    const int rank = tieRank(row, id);
    // Cheaper wins; a tie goes by rank, else to the earlier item.
    if (cost < bestCost || (cost == bestCost && rank < bestRank)) {
      best = id;
      bestCost = cost;
      bestRank = rank;
    }
  }
  return best.empty() ? std::string(row.fallback) : best;
}

std::string roleDefaultModel(const char* slot, DefaultRole role, const std::string& catalogCsv,
                             bool harvested) {
  const RoleDefault* row = roleDefaultRow(slot, role);
  if (!row) return std::string();
  if (!harvested || catalogCsv.empty()) return row->fallback;
  return pickInClass(*row, catalogCsv, defaultPriceBound(*row, catalogCsv));
}

std::string keptRoleDefault(const char* slot, DefaultRole role, const std::string& catalogCsv, bool harvested,
                            const NamedDefaults& named, uint32_t now) {
  const RoleDefault* row = roleDefaultRow(slot, role);
  const uint32_t until = named.until[(int)role];
  if (!row || !until) return roleDefaultModel(slot, role, catalogCsv, harvested);
  if (!now || until > now) return row->fallback;
  std::string rest;   // past its announced end: the short list stored before it still names it
  for (const std::string& id : choiceItems(catalogCsv))
    if (id != row->fallback) rest += (rest.empty() ? "" : ",") + id;
  return roleDefaultModel(slot, role, rest, harvested);
}

// ---- the turn in flight ---------------------------------------------------------

namespace {
thread_local TurnRole t_turnRole = TurnRole::Owner;
}  // namespace

TurnRole currentTurnRole() { return t_turnRole; }

BackgroundTurnScope::BackgroundTurnScope() : prev_(t_turnRole) {
  t_turnRole = TurnRole::Background;
}
BackgroundTurnScope::~BackgroundTurnScope() { t_turnRole = prev_; }

}  // namespace orch
}  // namespace nimbus
