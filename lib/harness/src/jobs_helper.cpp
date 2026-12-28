// What the job engine gives a helper (a sub-agent of engine 2), lane E2-SUB1: the files, the skill and the chat's last messages
// of a start, and the provider that can take them (plain/helper_files.h). A part of JobEngine; engine 1 has none of it.
#include "nimbus/harness/jobs.h"

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/billing_refusal.h"   // refusalWhy - the one cause decision
#include "nimbus/orch/connectors_wire.h"   // isFileSkill, isProviderBuiltinTool
#include "nimbus/orch/file_aids.h"         // join
#include "nimbus/orch/router_route.h"

namespace agent {

namespace orch = nimbus::orch;
namespace tr = plain::texts::tool_results;
using nimbus::orch::aids::detail::join;

bool JobEngine::isProvidersOwn(const std::string& skill) {
  // "deep-research" names a model of a provider's (openai_adapter.cpp). Engine 2 has no built-in capsules: its image leaves
  // builtin_skills.cpp out (tools/engine/engine1_only.txt), so nothing here may call into it.
  return orch::isFileSkill(skill) || orch::isProviderBuiltinTool(skill) || skill == "deep-research" || skill == "deep_research";
}

// What the start's skill or connector name stands for. Returns why it cannot go along, "" when it can.
std::string JobEngine::giveNamed(const std::string& skill, const std::string& chatId, plain::HelperStart& s) const {
  if (skill.empty() || isProvidersOwn(skill) || !d_.helperNamed) return std::string();
  using Is = plain::HelperNamed::Is;
  s.named = d_.helperNamed(skill);
  if (s.named.is == Is::Skill && s.skill.empty()) return join({tr::kNamedSkill, skill, tr::kHelperEmpty});
  const bool skills = s.named.is == Is::Skill || s.named.is == Is::SkillWaits || s.named.is == Is::SkillOwnTurns;
  if (skills || chatIsOwner(chatId)) return plain::namedCannot(s.named, skill);
  if (s.named.is == Is::Connector) return s.named = plain::HelperNamed{}, std::string();   // refuseOwnersConnector says it
  return plain::namedCannot(plain::HelperNamed{}, skill);   // the state of the owner's connectors is not for others
}

// The saved skill and the chat's block of a start, as they are now.
void JobEngine::giveSkillAndChat(const std::string& skill, const std::string& chatId, bool noChat,
                                 plain::HelperStart& s) const {
  s.skillId = skill;
  if (!skill.empty() && d_.resolveSkill) s.skill = d_.resolveSkill(skill);
  if (d_.chatContext && !noChat) s.chat = d_.chatContext(chatId);
  s.cannot = giveNamed(skill, chatId, s);
}

plain::HelperStart JobEngine::planStart(const orch::Spawn& s, const std::string& chatId) {
  plain::HelperStart plan;
  if (!checksStarts()) return plan;
  giveSkillAndChat(s.skill, chatId, origin_.unattended || s.fresh, plan);   // unattended: a turn nobody wrote (RB-Q2a)
  const std::vector<std::string> none;   // ruling 76: a turn nobody is writing gives no files, and its start says so
  plain::checkStart(d_.helperFiles, {chatId, s.task, origin_.unattended ? none : s.attach}, /*load=*/false, plan);
  if (!plan.cannot.empty()) return plan;
  PendingSpawn p;
  nameSpawn(p, s, chatId);
  p.task = s.task;
  plan.cannot = whereItRuns(p, plan);
  return plan;
}

// Its files are looked up again: the start may have waited for a free place. One that left, grew or can no longer be read,
// or that nobody takes any more, ends it here, before anything is sent or paid.
bool JobEngine::loadStart(const PendingSpawn& p, plain::HelperStart& got) {
  giveSkillAndChat(p.skill, p.chatId, p.unattended || p.fresh, got);
  plain::checkStart(d_.helperFiles, {p.chatId, p.task, p.attach}, /*load=*/true, got);
  if (got.cannot.empty()) got.cannot = whereItRuns(p, got);
  if (got.cannot.empty()) return true;
  const std::string why = got.whyNot(), line = join({tr::kHelperNotStartedLine, why, "."});
  hlog::logf("orchestrator: spawn '%s' not started (%s)", p.name, why.c_str());
  got.closed.empty() ? deliver(p.chatId, line) : deliverAccount(p.chatId, line);
  noteSpawnRefused(p.chatId, p.name, p.task, why, got.closed.empty() ? Refusal::Anyone : Refusal::Account);
  return false;
}

// ---- what its report says ------------------------------------------------------------------------------------------------

std::string JobEngine::ranText(const orch::JobRecord& rec) const {
  if (!checksStarts()) return std::string();
  std::string provider, model;
  for (const LedgerEntry& e : ledger_)
    if (e.tag == rec.tag) provider = e.askedProvider, model = e.asked;
  return plain::runnerText(tr::kAgentOn, join({rec.backend, "/", rec.model}), provider, model);
}

std::string JobEngine::notFetched(const char* file) {
  std::string name = file;   // the provider's word for it: it ends neither the line nor the mark
  for (char& c : name)
    if ((unsigned char)c < 0x20 || c == '[' || c == ']') c = ' ';
  return join({tr::kFileNotFetched, name, "]"});
}

// ---- who can take it -------------------------------------------------------------------------------------------------------

std::string JobEngine::modelRunOn(const std::string& provider, const std::string& model, const std::string& skill) const {
  const ManagedAgentAdapter* a = d_.fabric ? d_.fabric->adapterFor(provider.c_str()) : nullptr;
  if (!a) return model;
  Directive d;
  d.model = model.empty() ? nullptr : model.c_str();
  d.skill = skill.empty() ? nullptr : skill.c_str();
  const plain::HelperStart none;
  d.files = giving_ ? giving_ : &none;
  return a->modelRun(d);
}

std::string JobEngine::subModelRunOn(const std::string& provider, const std::string& skill) const {
  return modelRunOn(provider, modelChoiceOn(provider, std::string()).model, skill);
}

// Cumulo is many models behind one key: what the one picked for helpers does not take, the shipped one may (lane E2-CUM1).
std::string JobEngine::takingModel(const std::string& provider, const std::string& model, const plain::HelperStart& s) const {
  if (provider != "cumulo" || !d_.subDefault || !s.picky() || !plain::notTakenBy(provider, model, s).why) return model;
  const orch::RouterRoute route = orch::resolveRouterRoute(d_.subDefault(provider));   // named as Cumulo's list names it, for the next start
  const std::string other = join({route.upstream, "/", route.model});
  return route.model.empty() || plain::notTakenBy(provider, other, s).why ? model : other;
}

std::string JobEngine::givenModel(const std::string& provider, const std::string& model, std::string& swapped) const {
  const std::string takes = giving_ ? takingModel(provider, model, *giving_) : model;
  if (takes != model) swapped = join({model, tr::kHelperTookOther, takes});
  return takes;
}

bool JobEngine::plainRequests(const std::string& provider) {
  return provider == "zai" || provider == "cumulo" || provider == "custom";
}

bool JobEngine::helperSearches(const PendingSpawn& p) const {
  std::string provider = p.provider[0] ? std::string(p.provider) : firstSubProvider();
  if (d_.providerHasKey && !provider.empty() && !d_.providerHasKey(provider))
    provider = routerOffer(provider, p.model).empty() ? firstSubProvider() : std::string("cumulo");
  return !provider.empty() && !plainRequests(provider);
}

void JobEngine::refuseConnectorPlainly(const PendingSpawn& p) {
  const std::string skill = p.skill;
  hlog::logf("orchestrator: spawn refused (connector %s is the owner's, chat %s)", skill.c_str(), p.chatId);
  deliver(p.chatId, join({tr::kHelperNotStartedLine, "the ", skill, tr::kConnectorOwnersLine}));
  noteSpawnRefused(p.chatId, p.name, p.task, skill + tr::kConnectorOwners, Refusal::Anyone);
}

// nextSubProvider's question while a start is in hand (Giving): does this provider's helper take its photos and PDFs?
bool JobEngine::takesStart(const std::string& provider) const {
  if (!giving_ || !giving_->picky()) return true;
  const std::string model = modelRunOn(provider, modelChoiceOn(provider, givingModel_).model, giving_->skillId);
  return !plain::notTakenBy(provider, model, *giving_).why;
}

// Why `provider` refused a start, when that is about its account (credit, a limit, a plan): the reason by the one cause decision,
// where the FabricErr alone says "had an error". "" for every other reason.
std::string JobEngine::accountRefused(const std::string& provider, bool shortOfCredit) const {
  if (shortOfCredit)   // Cumulo's alone: credit is left, and too little for the most this call could cost
    return join({tr::kHelperNotStartedLine, orch::findProviderSlot("cumulo")->label, " ", orch::refusalWhy(orch::RefusalWords::RouterClamp), ". ",
                 orch::refusalFix(orch::RefusalWords::RouterClamp), "."});
  const orch::ParkVerdict v = orch::providerPark().peek(provider.c_str(), orch::PaidSeam::Spawn, 0, d_.platform.nowMs());
  return v.open || v.kind != orch::ParkKind::Billing ? std::string() : join({tr::kHelperNotStartedLine, orch::parkWords(provider.c_str(), v), "."});
}

// The keyed and open providers whose helper takes these files with the model it would run, in the owner's order; `why`: what
// speaks against the others.
std::string JobEngine::takersOf(const plain::HelperStart& s, uint8_t& why) const {
  std::string takers;
  std::vector<std::string> tried;
  for (std::string p = nextSubProvider(tried); !p.empty(); p = nextSubProvider(tried)) {
    tried.push_back(p);
    const std::string model = takingModel(p, subModelRunOn(p, s.skillId), s);
    const uint8_t no = plain::notTakenBy(p, model, s).why;
    why |= no;
    if (!no) takers += join({takers.empty() ? "" : ", ", p, p == "cumulo" ? "/" + model : std::string()});   // one of its many
  }
  return takers;
}

std::string JobEngine::whereItRuns(const PendingSpawn& p, plain::HelperStart& got) {
  if (!d_.fabric) return std::string();
  std::string provider, model;
  ManagedAgentAdapter* a = nullptr;
  bool routed = false, forTheFiles = false;
  {
    const While looking(looking_);
    {
      const Giving giving(*this, got, p.model);
      routed = routeSpawn(p, provider, model, a);
    }
    forTheFiles = !routed && got.picky() && routeSpawn(p, provider, model, a);   // it would run without them
  }
  if (!routed && !forTheFiles) return std::string();   // another reason (a key, a park): the start itself finds and tells it
  model = modelRunOn(provider, model, p.skill);
  got.runsOn = join({provider, "/", model});
  const plain::Refused no = plain::notTakenBy(provider, model, got);
  return no.why ? whoTakes(p.chatId, no, forTheFiles, got) : std::string();
}

// The reason of a start that `no` refused, and who takes it. Which providers have a key is the owner's to know (E2-SML2):
// another chat reads that it cannot go, or not now, and no more.
std::string JobEngine::whoTakes(const std::string& chatId, const plain::Refused& no, bool forTheFiles, plain::HelperStart& got) {
  uint8_t why = 0;
  const bool owners = ownersChat(chatId);
  const std::string takers = takersOf(got, why);
  if (!takers.empty() && owners) return join({no.text, tr::kHelperTakers, takers});
  if (takers.empty()) {   // a keyed provider that is closed for now (its credit, its key, a budget, a limit) may take it
    const Giving giving(*this, got, "");
    std::string closed;
    (void)nextSubProvider({}, &closed);
    if (!closed.empty()) {
      if (owners) got.closed = closed;
      else hlog::accountHidden(chatId, closed);
      return forTheFiles ? plain::takenByNone(got, 0) + tr::kHelperNow : no.text;
    }
  }
  return forTheFiles ? plain::takenByNone(got, owners ? why : 0) : no.text;
}

}  // namespace agent
#endif
