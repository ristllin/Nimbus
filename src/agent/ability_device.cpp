#include "ability_device.h"

#include <atomic>
#include <memory>
#include <mutex>

#ifdef ARDUINO
#include <WiFiClientSecure.h>

#include "../sys/net_util.h"   // tlsSetup, tlsClose, connectHost
#endif
#include "../sys/agent_log.h"
#include "agent_config.h"      // CUMULO_HOST_DEFAULT, MISTRAL_HOST
#include "device_notice.h"     // toOwner
#include "fs_atomic.h"         // flashMounted
#include "model_refresh.h"     // request: the list of a Cumulo key that has none stored
#include "nimbus/orch/embedding.h"        // embedOverCumulo
#include "nimbus/orch/head_switch.h"      // parkPause, pauseHolds
#include "nimbus/orch/safety_activity.h"  // cumuloHostFromBase
#include "store.h"
#include "transport_tls.h"     // deviceProviderDeps

namespace agent {
namespace ability {

namespace {

namespace orch = nimbus::orch;
constexpr uint32_t kFirstLookMs = 60000;    // the first turns after a start go first
constexpr uint32_t kLookEveryMs = 30000;
constexpr uint32_t kLeastListMs = 3000;     // with less left of a refresh's time no connection is opened
constexpr char kCumulo[] = "cumulo";

// Cumulo's list as last stored, and which of its routes were refused since. The turn task, the web server's and the
// main loop read it.
std::mutex g_mx;
orch::RouterAbilities g_list;
bool g_loaded = false;
uint8_t g_gone = 0;

std::atomic<bool> g_answered{false};   // in this start Cumulo answered for its list: with one, or that it has none
std::atomic<uint32_t> g_listAt{0};     // and when, in ms of this start
std::atomic<uint32_t> g_voiceEnded[2]; // the own keys whose voice is not there any more (fingerprints): OpenAI, Mistral
std::atomic<bool> g_newToTell{false};
std::atomic<uint32_t> g_toldNow{0};    // what was told and could not be stored: it counts in this start all the same

orch::RouterAbilities list(uint8_t* gone = nullptr) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!g_loaded && agent::flashMounted()) {
    orch::parseRouterAbilities(store::routerAbilities(), g_list);
    g_loaded = true;
  }
  if (gone) *gone = g_gone;
  return g_list;
}

void setList(const orch::RouterAbilities& now) {
  std::lock_guard<std::mutex> lk(g_mx);
  g_list = now;
  g_loaded = true;
  g_gone = 0;
}

// A list that Cumulo may have and this device has not, one of whose routes Cumulo refused since, or one that got too old
// (after a start nobody knows how old it is). A key that Cumulo rejected is the owner's to fix: nothing is asked with it.
bool wantsList(uint32_t nowMs) {
  if (!store::hasCumuloKey() || store::verifyResult(kCumulo) == 0) return false;
  uint8_t gone = 0;
  const orch::RouterAbilities have = list(&gone);
  const uint32_t age = orch::routerListAgeMs(have);
  if (!g_answered.load()) return gone || have.empty() || age;
  return gone || (age && nowMs - g_listAt.load() >= age);
}

bool keyed(orch::Who w) {
  switch (w) {
    case orch::Who::Cumulo:    return store::hasCumuloKey();
    case orch::Who::OpenAI:    return store::hasOpenaiKey();
    case orch::Who::Anthropic: return store::hasAnthropicKey();
    case orch::Who::Mistral:   return store::hasMistralKey();
    case orch::Who::Zai:       return store::hasZaiKey();
    case orch::Who::Tavily:    return store::hasTavilyKey();
    default:                   return false;
  }
}

// A read of the park, not an ask: this runs on every tool listing, and asking would spend a parked provider's one
// re-check on nothing.
bool open(orch::Who w, orch::PaidSeam seam, uint32_t now) {
  return !orch::pauseHolds(orch::parkPause(orch::whoSlug(w), seam, now, /*dueIsOpen=*/true));
}

String keyOf(orch::Who w) {
  return w == orch::Who::Anthropic ? store::anthropicKey() : w == orch::Who::Zai ? store::zaiKey() : doorOf(w).key;
}
// The provider refused the saved key with a 401 (lane E2-CURF): its last check said so, or an answer since. One that was not
// checked yet is no refused key, nor one that may not read the model list (a 403): it may do all the rest.
bool refused(orch::Who w) {
  const char* slug = orch::whoSlug(w);
  if (store::keyRefused(slug)) return true;
  orch::ProviderPark& park = orch::providerPark();   // the key is read only where there is something to compare it with
  return park.keyRefused(slug, 0) && park.keyRefused(slug, orch::parkKeyFingerprint(keyOf(w).c_str()));
}

uint32_t keyMark(orch::Who w) { return orch::parkKeyFingerprint(doorOf(w).key.c_str()); }
std::atomic<uint32_t>& endedMark(orch::Who w) { return g_voiceEnded[w == orch::Who::Mistral]; }
uint8_t endedVoices() {
  uint8_t bits = 0;
  for (orch::Who w : {orch::Who::OpenAI, orch::Who::Mistral}) {
    const uint32_t mark = endedMark(w).load();
    if (mark && mark == keyMark(w)) bits |= orch::whoBit(w);
  }
  return bits;
}

orch::PaidSeam seamOf(orch::Ability a) {
  switch (a) {
    case orch::Ability::ImageMake: return orch::PaidSeam::ImageGen;
    case orch::Ability::VoiceIn:   return orch::PaidSeam::Stt;
    case orch::Ability::VoiceOut:  return orch::PaidSeam::Tts;
    default:                       return orch::PaidSeam::Chat;
  }
}

// Whose monthly limit on tokens or calls is reached, without a wait on any task (the main loop asks too, ruling 685): while a
// write holds the ledger, the last answer.
uint8_t overNow(uint8_t keyed) {
  static std::atomic<uint8_t> s_over{0};
  uint8_t over = s_over.load();
  for (uint8_t i = uint8_t(orch::Who::Cumulo); i <= uint8_t(orch::Who::Tavily); ++i) {
    const uint8_t bit = orch::whoBit(orch::Who(i));
    bool now = false;
    if (!(keyed & bit)) over &= ~bit;
    else if (store::overBudgetNow(orch::whoSlug(orch::Who(i)), now, /*wait=*/false)) over = now ? over | bit : over & ~bit;
    else break;   // the same lock holds them all
  }
  s_over.store(over);
  return over;
}

std::string newNotice(uint32_t& told) {
  orch::AbilityView v = view();
  v.over = overNow(v.keyed);   // Tavily's calls used up: whoever searches next is told of
  return orch::abilityNotice(v, /*hosted=*/false, told);
}

}  // namespace

#ifdef ARDUINO
// The answer's status, and its body (at most the largest list this reads, past which it is no list).
static int getList(const Door& door, uint32_t budgetMs, std::string& body) {
  const uint32_t deadline = millis() + budgetMs;
  auto inTime = [deadline] { return (int32_t)(millis() - deadline) < 0; };
  WiFiClientSecure c;
  tlsSetup(c);
  const uint32_t half = budgetMs / 2;   // to connect, and as much for the handshake: both inside the budget
  c.setHandshakeTimeout((half + 999) / 1000);
  c.setConnectionTimeout(half);
  if (!connectHost(c, door.host.c_str(), 443, (int32_t)half)) {
    tlsClose(c);
    return 0;
  }
  c.printf("GET /router/abilities HTTP/1.0\r\nHost: %s\r\nAuthorization: Bearer %s\r\n", door.host.c_str(), door.key.c_str());
  c.print("Accept-Encoding: identity\r\nUser-Agent: Nimbus\r\nConnection: close\r\n\r\n");
  std::string raw;
  while (inTime() && raw.size() < orch::kRouterAbilitiesMax + 2048) {
    if (c.available()) raw += char(c.read());
    else if (!c.connected()) break;
    else vTaskDelay(1);
  }
  tlsClose(c);
  const size_t head = raw.find("\r\n\r\n");
  if (head == std::string::npos) return 0;
  body = raw.substr(head + 4);
  return atoi(raw.c_str() + raw.find(' ') + 1);
}
#else
int getList(const Door& door, uint32_t budgetMs, std::string& body);   // test_ability_device answers
#endif

orch::AbilityView view(orch::PaidSeam seam) {
  orch::AbilityView v;
  const uint32_t now = millis();
  v.setting = orch::mergeTold(store::abilitySetting(), g_toldNow.load());
  for (uint8_t i = uint8_t(orch::Who::Cumulo); i <= uint8_t(orch::Who::Tavily); ++i) {
    const orch::Who w = orch::Who(i);
    if (!keyed(w)) continue;
    v.keyed |= orch::whoBit(w);
    if (open(w, seam, now)) v.open |= orch::whoBit(w);
    if (refused(w)) v.refused |= orch::whoBit(w);
  }
  v.voiceInProv = store::sttChosen().c_str();
  v.voiceOutProv = store::ttsChosen().c_str();
  v.voiceOutOn = store::ttsEnabled();
  v.router = list(&v.gone);
  v.unread = v.router.empty() && !g_answered.load();
  v.ended = endedVoices();
  return v;
}

orch::AbilityState state(orch::Ability a) { return orch::abilityState(a, view(seamOf(a))); }

orch::AbilityView viewToCall(orch::Ability a) {
  orch::AbilityView v = view(seamOf(a));
  uint8_t under = 0;
  for (uint8_t row = 0;;) {
    const orch::Who w = orch::abilityRoute(a, v, row).who;   // Auto: there is no such row
    const uint8_t bit = orch::whoBit(w);
    if (w == orch::Who::Auto || (v.over & bit)) return v;    // a row over its limit: it is the one that stays, paused
    if (!(under & bit) && store::providerOverBudget(orch::whoSlug(w))) {
      v.over |= bit;   // who comes next is asked with that known: Tavily's calls used up, Mistral or Z.ai search
      continue;
    }
    under |= bit;
    ++row;
  }
}

std::unique_ptr<const providers::ProviderDeps> deps() {
  std::unique_ptr<providers::ProviderDeps> pd(new providers::ProviderDeps(deviceProviderDeps()));
  pd->abilityView = [] { return viewToCall(orch::Ability::Search); };
  pd->cumuloHead = [](providers::ProviderDeps& d) {
    d.routerBase = [] { return std::string(doorOf(orch::Who::Cumulo).host.c_str()); };
    d.routerKey = [] { return std::string(store::cumuloKey().c_str()); };
  };
  return pd;
}

Door doorOf(orch::Who who) {
  switch (who) {
    case orch::Who::OpenAI:  return {"api.openai.com", store::openaiKey()};
    case orch::Who::Mistral: return {MISTRAL_HOST, store::mistralKey()};
    case orch::Who::Cumulo:
      return {orch::cumuloHostFromBase(store::cumuloBase().c_str(), CUMULO_HOST_DEFAULT).c_str(), store::cumuloKey()};
    default: return {};
  }
}

void routeRefused(orch::Ability a) {
  std::lock_guard<std::mutex> lk(g_mx);
  g_gone |= orch::abilityBit(a);
  alogf("abilities: cumulo's route %u is not there; closed until its next list", (unsigned)a);
}

void voiceEnded(orch::Who who) {
  endedMark(who).store(keyMark(who));
  alogf("abilities: the %s key's voice has ended", orch::whoSlug(who));
}

void afterCumuloList(uint32_t budgetMs) {
  if (budgetMs < kLeastListMs) return;   // tick() asks again
  std::string body;
  const Door door = doorOf(orch::Who::Cumulo);
  const int status = getList(door, budgetMs, body);
  if (door.key != store::cumuloKey()) return;   // replaced meanwhile: this is not the new key's list
  orch::RouterAbilities now;
  const bool read = status == 200 && body.size() <= orch::kRouterAbilitiesMax && orch::parseRouterAbilities(body, now);
  alogif("abilities: cumulo's list: HTTP %d, %u bytes%s", status, (unsigned)body.size(), read ? "" : ", not used");
  if (!read && status != 404) return;   // no answer, or none this version can read: what is stored stands
  setList(now);
  g_listAt.store(millis());
  g_answered.store(true);
  if (!store::setRouterAbilities(read ? body : std::string()))
    alog("abilities: cumulo's list is used, but could not be stored");
}

void keyAnswered(const String& provider) {
  const orch::Who w = orch::whoFromSlug(provider.c_str());
  if (w != orch::Who::Auto)
    orch::providerPark().keyWorks(orch::whoSlug(w), orch::parkKeyFingerprint(keyOf(w).c_str()));
}

bool embedsOverCumulo(const char* provider) {
  const orch::Who w = orch::whoFromSlug(provider);
  return orch::embedOverCumulo(provider).known && keyed(w) && refused(w) && store::hasCumuloKey() && !refused(orch::Who::Cumulo);
}

void cumuloKeyChanged() {
  setList(orch::RouterAbilities());
  g_answered.store(false);
  if (!store::setRouterAbilities(std::string())) alog("abilities: the list of the Cumulo key before could not be removed");
}

void begin() {
  (void)list();   // this module's lock, and the stored list's
  (void)store::changeAbilitySetting([](uint32_t s) { return s; });   // the setting's; nothing is written
}

void tick(uint32_t nowMs) {
  static uint32_t s_next = kFirstLookMs;
  if ((int32_t)(nowMs - s_next) < 0) return;
  s_next = nowMs + kLookEveryMs;
  // At most once an hour: the model lists' queue refuses a request sooner after the last run.
  if (wantsList(nowMs)) model_refresh::request(kCumulo, "abilities");
  uint32_t told = 0;
  g_newToTell.store(!newNotice(told).empty());
}

bool noticePending() { return g_newToTell.load(); }

void sendNotice() {
  g_newToTell.store(false);
  uint32_t told = 0;
  const std::string text = newNotice(told);
  if (text.empty() || !notice::toOwner(String(text.c_str()), nullptr)) return;   // not accepted: the next look asks again
  const uint32_t all = orch::mergeTold(g_toldNow.load(), told);
  const bool stored = store::changeAbilitySetting([all](uint32_t now) { return orch::mergeTold(now, all); });
  g_toldNow.store(stored ? 0 : all);
  if (!stored) alog("abilities: the notice was sent, but that could not be stored");
}

std::string pageJson() {
  orch::AbilityView v = view();
  v.over = overNow(v.keyed);
  v.chatProv = store::resolvedOrchHost().c_str();
  v.memoryProv = store::embedProvider().c_str();
  if (embedsOverCumulo(v.memoryProv.c_str())) v.memoryProv = kCumulo;
  return orch::abilitiesJson(v, /*hosted=*/false);
}

}  // namespace ability
}  // namespace agent
