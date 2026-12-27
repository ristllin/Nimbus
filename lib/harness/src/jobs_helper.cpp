// What the job engine gives a helper (a sub-agent of engine 2), lane E2-SUB1: the files, the skill and the chat's last messages
// of a start, and the provider that can take them (plain/helper_files.h). A part of JobEngine; engine 1 has none of it.
#include "nimbus/harness/jobs.h"

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/connectors_wire.h"   // isFileSkill, isProviderBuiltinTool

namespace agent {

namespace orch = nimbus::orch;
namespace tr = plain::texts::tool_results;

// The saved skill and the chat's block of a start, as they are now.
void JobEngine::giveSkillAndChat(const std::string& skill, const std::string& chatId, bool noChat,
                                 plain::HelperStart& s) const {
  s.skillId = skill;
  if (!skill.empty() && d_.resolveSkill) s.skill = d_.resolveSkill(skill);
  if (d_.chatContext && !noChat) s.chat = d_.chatContext(chatId);
}

bool JobEngine::isPlainSkill(const std::string& skill) const {
  // "deep-research" names a model of a provider's (openai_adapter.cpp). Engine 2 has no built-in capsules: its image leaves
  // builtin_skills.cpp out (tools/engine/engine1_only.txt), so nothing here may call into it.
  if (orch::isFileSkill(skill) || orch::isProviderBuiltinTool(skill) || skill == "deep-research" || skill == "deep_research") return false;
  return !d_.connectorProvider || d_.connectorProvider(skill).empty();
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
  hlog::logf("orchestrator: spawn '%s' not started (%s)", p.name, got.cannot.c_str());
  deliver(p.chatId, tr::kHelperNotStartedLine + got.cannot + ".");
  noteSpawnRefused(p.chatId, p.name, p.task, got.cannot, Refusal::Anyone);
  return false;
}

// ---- who can take it -------------------------------------------------------------------------------------------------------

std::string JobEngine::modelRunOn(const std::string& provider, const std::string& model, const std::string& skill) const {
  const ManagedAgentAdapter* a = d_.fabric ? d_.fabric->adapterFor(provider.c_str()) : nullptr;
  if (!a) return model;
  Directive d;
  d.model = model.empty() ? nullptr : model.c_str();
  d.skill = skill.empty() ? nullptr : skill.c_str();
  static const plain::HelperStart kNone;
  d.files = giving_ ? giving_ : &kNone;
  return a->modelRun(d);
}

std::string JobEngine::subModelRunOn(const std::string& provider, const std::string& skill) const {
  return modelRunOn(provider, modelChoiceOn(provider, std::string()).model, skill);
}

// nextSubProvider's question while a start is in hand (Giving): does this provider's helper take its photos and PDFs?
bool JobEngine::takesStart(const std::string& provider) const {
  if (!giving_ || !giving_->media()) return true;
  const std::string model = modelRunOn(provider, modelChoiceOn(provider, givingModel_).model, giving_->skillId);
  return !plain::notTakenBy(provider, model, giving_->files).why;
}

// The keyed and open providers whose helper takes these files with the model it would run, in the owner's order; `why`: what
// speaks against the others.
std::string JobEngine::takersOf(const plain::HelperStart& s, uint8_t& why) const {
  std::string takers;
  std::vector<std::string> tried;
  for (std::string p = nextSubProvider(tried); !p.empty(); p = nextSubProvider(tried)) {
    tried.push_back(p);
    const uint8_t no = plain::notTakenBy(p, subModelRunOn(p, s.skillId), s.files).why;
    why |= no;
    if (!no) takers += (takers.empty() ? "" : ", ") + p;
  }
  return takers;
}

std::string JobEngine::whereItRuns(const PendingSpawn& p, plain::HelperStart& got) {
  if (!d_.fabric) return std::string();
  std::string provider, model;
  ManagedAgentAdapter* a = nullptr;
  looking_ = true;
  bool routed = false;
  {
    const Giving giving(*this, got, p.model);
    routed = routeSpawn(p, provider, model, a);
  }
  const bool forTheFiles = !routed && got.media() && routeSpawn(p, provider, model, a);   // it would run without them
  looking_ = false;
  if (!routed && !forTheFiles) return std::string();   // another reason (a key, a park): the start itself finds and tells it
  uint8_t why = 0;
  if (!forTheFiles) {
    model = modelRunOn(provider, model, p.skill);
    got.runsOn = provider + "/" + model;
    const plain::Refused no = plain::notTakenBy(provider, model, got.files);
    if (!no.why) return std::string();
    const std::string takers = takersOf(got, why);
    return no.text + (takers.empty() ? std::string() : tr::kHelperTakers + takers);
  }
  (void)takersOf(got, why);
  return plain::takenByNone(got.files, why);
}

}  // namespace agent
#endif
