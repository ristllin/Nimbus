#include "degraded_device.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include "nimbus/harness/plain/chat_binding.h"   // fallbackPicks
#include "nimbus/harness/plain/head_slot.h"      // kHeadSlots
#include "nimbus/orch/model_choices.h"           // choiceItems: his order of providers

#include "../sys/agent_log.h"
#include "files_subsystem.h"
#include "memory_subsystem.h"
#include "store.h"
#include "store_config.h"   // storedKeyOf
#include "telegram.h"

namespace agent {
namespace degraded {

namespace {

using namespace nimbus::orch;

constexpr uint32_t kTickMs = 2000;
// The first seconds are the boot's: the park's file loads, Wi-Fi joins.
constexpr uint32_t kBootQuietMs = 15000;

struct State {
  ServingTracker tracker;
  DegradedDebounce debounce;   // guarded by mx
  std::mutex mx;
  uint32_t lastTickMs = 0;
  bool ticked = false;
  // The last embedding answer: a busy card lock keeps it.
  memory::EmbedHealth embed;
};

// Allocated once by begin() in setup(), before any task that reads it runs; null until then
// (every entry point answers "nothing degraded"). A plain pointer, so no guard variable.
State* s_state = nullptr;
State* state() { return s_state; }

ParkedFact factOf(const ParkEntry& e) {
  ParkedFact p;
  p.provider = e.provider;
  p.kind = e.kind;
  p.httpStatus = e.httpStatus;
  p.seamMask = e.seamMask;
  p.paused = e.paused;
  p.cause = e.cause;
  return p;
}

// Is the head held off for the chat, as a turn would meet it? A refusal park that covers
// the chat seam and whose re-check is not due (a due re-check is the next request), or the
// provider's own limit. The monthly spend ceiling is not here: it pauses every provider
// and refuses the turn, so no fallback turn is served, and it has its own line.
bool headHeldOff(const ParkEntry& e, ParkedFact& why) {
  const bool parkedForChat = e.kind != ParkKind::None && (e.seamMask & (1u << (uint8_t)PaidSeam::Chat)) &&
                             !(e.recheckInMs == 0 && !e.probing);
  const uint8_t own = e.paused & uint8_t(~kPauseSpendCeiling);
  if (!parkedForChat && !own) return false;
  why = factOf(e);
  why.paused = own;
  if (!parkedForChat) why.kind = ParkKind::None;
  return true;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-FBK1: a provider with a key that nothing holds off answers meanwhile. By the pauses in the entries (the limits in
// money are such pauses). Token and call budgets do not count here: store::providerOverBudget waits for the ledger's lock,
// which a turn's end holds across its writes, and this runs on the main loop.
bool anyAnswers(const ParkEntry* entries, size_t n) {
  for (const char* slug : plain::kHeadSlots) {   // the custom endpoint too
    ParkedFact why;
    bool open = true;
    for (size_t i = 0; i < n && open; ++i)
      open = std::strcmp(entries[i].provider, slug) || !((entries[i].paused & kPauseSpendCeiling) || headHeldOff(entries[i], why));
    if (open && store::providerHasKey(String(slug))) return true;
  }
  return false;
}
#endif

void collectProviders(State& s, DegradedFacts& f, uint32_t nowMs) {
  ParkEntry entries[ProviderPark::kMaxProviders];
  const size_t n = providerPark().snapshot(entries, ProviderPark::kMaxProviders, nowMs);
  for (size_t i = 0; i < n; ++i) {
    // A park of a provider whose key is gone is history, not news.
    if (!store::providerHasKey(String(entries[i].provider))) continue;
    f.parks.push_back(factOf(entries[i]));
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!f.parks.empty()) f.otherAnswers = anyAnswers(entries, n);
#endif
  FallbackFact& fb = f.fallback;
  fb = s.tracker.fact(nowMs);
  if (!fb.active) return;
  for (size_t i = 0; i < n; ++i) {
    if (fb.head != entries[i].provider) continue;
    ParkedFact why;
    if (!headHeldOff(entries[i], why)) break;
    const ParkReason r = degradedParkReason(why);
    fb.headClosed = true;
    fb.headWhy = r.phrase;
    fb.headFix = r.fix;
    break;
  }
}

void collectMemory(State& s, DegradedFacts& f) {
  memory::EmbedHealth h;
  if (memory::embedHealth(h)) s.embed = h;   // busy: the last answer stands
  f.embedParked = s.embed.parked;
  f.pendingEmbeds = s.embed.pending;
  f.embedKind = s.embed.kind;       // why: the reason one tap away names the real cause
  f.embedDetail = s.embed.detail;
  f.storeFull = files::storeFullActive();
  f.flashFull = memory::flashFull();
  f.clockSynced = memory::clockSynced();
}

void collectTelegram(DegradedFacts& f) {
  const telegram::Health h = telegram::health();
  f.telegram.configured = h.tokenSet;
  f.telegram.taskAlive = h.taskAlive;
  f.telegram.authRejected = h.authRejected;
  f.telegram.fails = h.fails;
  f.telegram.idleMs = h.idleMs;
  f.telegram.turnBusy = h.busy;
  f.telegram.wifiUp = f.wifiUp;
}

// One durable line each time the shown set changes: "degraded: head_fallback,store_full gen=3"
// ("none" when it cleared), so what the owner saw and when is on disk, not only on the glass.
void logShown(const DegradedSet& set, uint32_t gen) {
  std::string ids;
  for (const DegradedCondition& c : set) {
    if (!ids.empty()) ids += ",";
    ids += degradedSlug(c.id);
  }
  alogf("degraded: shown=%s gen=%u", ids.empty() ? "none" : ids.c_str(), (unsigned)gen);
}

}  // namespace

void begin() {
  if (s_state) return;
  State* s = new (std::nothrow) State();
  if (!s) return;
  // A std::mutex is a pthread mutex on ESP-IDF: its FreeRTOS semaphore is created at the FIRST
  // lock, from internal RAM, and a failed allocation there aborts. Allocating the State does
  // not create it, so lock and unlock each one now, while memory is plentiful (the same
  // prime as g_webChatMx in main.cpp and g_turnOwnerMx in orchestrator.cpp). Otherwise the
  // first lock would be the main-loop tick at about 15 s uptime, a turn's noteTurn or an
  // /api/state, on whatever the heap looks like then.
  { std::lock_guard<std::mutex> prime(s->mx); }
  s->tracker.prime();
  s_state = s;   // published last: a task that sees the pointer never takes a first lock
}

void noteTurn(const std::string& requested, const std::string& served, const std::string& path, bool billed) {
  if (State* s = state()) s->tracker.noteTurn(requested, served, path, billed, (uint32_t)millis());
}

bool tick(uint32_t nowMs, bool orchestrator, bool wifiUp) {
  State* s = state();
  if (!s) return false;
  if (nowMs < kBootQuietMs) return false;
  if (s->ticked && nowMs - s->lastTickMs < kTickMs) return false;
  s->ticked = true;
  s->lastTickMs = nowMs;

  DegradedFacts f;
  f.orchestrator = orchestrator;
  f.uptimeMs = nowMs;
  f.wifiUp = wifiUp;
  if (orchestrator) {
    collectProviders(*s, f, nowMs);
    collectMemory(*s, f);
    collectTelegram(f);
  }
  const DegradedSet now = computeDegraded(f);
  DegradedSet after;
  uint32_t gen = 0;
  {
    std::lock_guard<std::mutex> lk(s->mx);
    if (!s->debounce.update(now, nowMs)) return false;
    after = s->debounce.shown();
    gen = s->debounce.generation();
  }
  logShown(after, gen);   // outside the lock: the durable log is the evidence a status line was up
  return true;
}

DegradedSet shown() {
  State* s = state();
  if (!s) return DegradedSet();
  std::lock_guard<std::mutex> lk(s->mx);
  return s->debounce.shown();
}

uint32_t generation() {
  State* s = state();
  if (!s) return 0;
  std::lock_guard<std::mutex> lk(s->mx);
  return s->debounce.generation();
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// What the owner's next message meets: the same head, rules, order, keys, budgets and pauses its turn reads. On the poll task,
// which may wait for the ledger.
bool othersAnswer(const std::string& except) {
  if (spendStop() != SpendStop::None) return false;   // his limit for everything, or today's: nobody is asked
  const uint32_t now = (uint32_t)millis();
  plain::FailoverAsk head;
  head.provider = store::resolvedOrchHost().c_str();
  head.model = store::orchModel(String(head.provider.c_str())).c_str();
  head.held = true;
  ParkEntry e;
  const bool parked = plain::parkEntryOf(head.provider, now, e) && e.kind != ParkKind::None;
  head.heldClass = plain::heldClassOf(parked ? e.kind : ParkKind::None, !parked || e.paused);
  plain::FallbackPlan plan;
  plan.rulesJson = store::fallbackRulesJson().c_str();
  plan.priority = choiceItems(std::string(store::providerPriority().c_str()));
  // Each service is asked here, and the rules get the list: a question asked through them has no bound the stack gate can read.
  std::vector<std::string> open;
  for (const char* p : plain::kHeadSlots) {
    const String slug(p);
    if (except == p || !store::providerHasKey(slug)) continue;
    bool over = false;
    (void)store::overBudgetNow(slug, over);   // sends the owner no notice of its own
    std::string why;
    if (!plain::headHeld(p, std::string(storedKeyOf(p).c_str()), over, now, why)) open.push_back(p);
  }
  const auto isOpen = [&open](const std::string& p) { return std::find(open.begin(), open.end(), p) != open.end(); };
  if (isOpen(head.provider)) return true;
  plan.open = isOpen;
  return !plain::fallbackPicks(plan, plain::fallbackContext(head)).empty();
}
#endif

void into(JsonObject out) {
  State* s = state();
  if (!s) {
    degradedInto(DegradedSet(), 0, out);
    return;
  }
  std::lock_guard<std::mutex> lk(s->mx);
  degradedInto(s->debounce.shown(), s->debounce.generation(), out);
}

}  // namespace degraded
}  // namespace agent
