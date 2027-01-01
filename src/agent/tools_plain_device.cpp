// tools_plain_device.cpp - the device side of engine 2's device, people, models and docs groups
// (lane E2-P-TOOLS; the registration is tools_plain_device.h). Binds engine 1's handlers where
// engine 1 registers them (main.cpp, memory_subsystem.cpp, device_log_tool.cpp, models_tool.h)
// and engine 1's device-action executors (orchestrator::fillDeviceApplyDeps over
// device_apply.cpp), never engine 1's turn machinery.
#include "tools_plain_device.h"

#include <algorithm>
#include <iterator>
#include <memory>

#include <solide/board.h>               // board().hasRing - the LED ring or the drawn one (E2-OWN1)

#include "../hw/tft_out.h"             // tft::backlight - the drawn ring shows while the screen is lit (E2-OWN1)
#include "nimbus/duty.h"               // kBacklightRestPct

#include "adapters/url_fetch.h"        // httpsGetStream - docs.online
#include "device_log_tool.h"           // devicelog::run - device.log
#include "nimbus/docs_online.h"        // the tool docs.online (lane E2-KNOW1)
#include "version.h"                    // NIMBUS_FW_VERSION
#include "nimbus/harness/plain/head_slot.h"   // kHeadSlots - the switch follows the slots (E2-R8a)
#include "nimbus/harness/plain/rails.h"   // dispatchTainted - the turn read outside content (E2-SET1)
#include "nimbus/orch/models_tool.h"   // registerModelsTool - models.list on a private registry
#include "orchestrator.h"              // fillDeviceApplyDeps, inScheduledTurn, currentChat, turnInFlight
#include "budget_command.h"            // changeAllowed, proposeFromAssistant, noteAssistantChange (E2-SPD1)
#include "spend_ceiling_store.h"       // the spending figures (E2-SPD1)
#include "settings_apply.h"             // the settings table's one writer (E2-SET1)
#include "telegram.h"                  // inTelegramTurn, turnIsVoiceNote: a spoken turn (E2-SET1)
#include "store.h"                     // ttsEnabled - the voice-replies switch, read at call time
#include "nimbus/orch/head_switch.h"   // parkPause - the head-switch guard (G86)

namespace agent {
namespace tools {

namespace {

// The executors as engine 1 builds them, read when the call runs (the voice switch is live). A
// head switch goes to any provider slot engine 2 runs on (lane E2-R8a, plain/head_slot.h).
DeviceApplyDeps controlDeps() {
  DeviceApplyDeps d;
  orchestrator::fillDeviceApplyDeps(d);
  d.ttsEnabled = store::ttsEnabled();
  // G86 (E2-Z8): engine 1's head-switch guard (headPauseFor): a held head moves only on the owner's word.
  d.headHost = [] { return std::string(store::resolvedOrchHost().c_str()); };   // E2-Z15 item 7: the head that runs
  d.headPause = [](const std::string& p) {
    nimbus::orch::HeadPause hp = nimbus::orch::parkPause(p, nimbus::orch::PaidSeam::Chat, (uint32_t)millis(), false);
    hp.overBudget = store::providerOverBudget(String(p.c_str()));
    return hp;
  };
  d.ownerMessage = [] { return orchestrator::turnOwnerMessage(); };
  d.nowMs = [] { return (uint32_t)millis(); };
  const auto valid = d.modelIsValid;
  d.modelIsValid = [valid](const std::string& p, const std::string& m) {
    const bool slot = std::find(std::begin(plain::kHeadSlots), std::end(plain::kHeadSlots), p) != std::end(plain::kHeadSlots);
    return slot && valid && valid(p, m);
  };
  return d;
}

nimbus::orch::ToolResult deviceLog(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
  return devicelog::run(a);
}

// Lane E2-KNOW1: the online page over the one bounded HTTPS GET the downloads use (same TLS work slot, same task).
// The window is kept as it streams; the transfer is cut once it is full.
bool docsGet(const std::string& path, size_t skip, size_t want, std::string& out, bool& more, std::string& err) {
  constexpr uint32_t kTimeMs = 20000;
  size_t seen = 0;
  const uint32_t t0 = millis();
  std::string type;
  const std::string url = std::string("https://") + nimbus::docs::kOnlineHost + path;
  const uint64_t n = urlfetch::httpsGetStream(
      url,
      [&](const uint8_t* p, size_t len) {
        const size_t from = seen < skip ? std::min(len, skip - seen) : 0;
        const size_t take = std::min(len - from, want - out.size());
        out.append(reinterpret_cast<const char*>(p) + from, take);
        seen += len;
        more = from + take < len;
        return !more && millis() - t0 < kTimeMs;
      },
      nimbus::docs::kOnlineMaxBytes, err, type, nullptr, kTimeMs);
  if (more) return true;   // cut on purpose: the window is full
  return n > 0;
}

}  // namespace

void registerPlainDevice(nimbus::orch::ToolRegistry& reg) {
  plaindevice::Handlers h;
  h.status = bound::deviceStatus;
  h.log = deviceLog;
  h.ota = bound::otaStatus;
  h.selftest = bound::selfTest;
  h.health = memory::bound::systemHealth;
  h.docsList = memory::bound::docsList;
  h.docsSearch = memory::bound::docsSearch;
  h.docsRead = memory::bound::docsRead;
  h.tenantList = memory::bound::tenantList;
  h.tenantSetRole = memory::bound::tenantSetRole;
  h.tenantSetQuota = memory::bound::tenantSetQuota;
  // Lane E2-KNOW1: docs.online is engine 2's alone, so it is registered here and not beside engine 1's docs tools.
  if (const auto* d = plain::toolDecl("docs.online"))
    reg.add("docs.online", d->description,
            [](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
              return nimbus::docs::online(a, NIMBUS_FW_VERSION, docsGet);
            },
            plain::declSchema(*d, false));
  plaindevice::ControlDeps c;
  c.unattended = [] { return orchestrator::inScheduledTurn(); };
  c.chat = [] {
    if (!orchestrator::turnInFlight()) return std::string();
    const String chat = orchestrator::currentChat();
    return std::string(chat.c_str(), chat.length());
  };
  c.apply = controlDeps;
  // E2-OWN1: the board table's LED ring, never a board name; without one, the drawn ring shows only while the
  // screen is lit above its rest level (main.cpp paints it on the status screen then).
  c.lightPlace = [] {
    if (solide::board().hasRing) return plaindevice::LightPlace::LedRing;
    return nimbus::hw::tft::backlight() > nimbus::kBacklightRestPct ? plaindevice::LightPlace::DrawnRing
                                                            : plaindevice::LightPlace::NotShown;
  };
  c.brightOvr = [] { return store::brightOvr(); };
  c.lightHoldMs = [] { return orchestrator::attnHoldMs(); };   // E2-SAY1
  // E2-SPD1: the four spending figures through the web page's setters; a cap's raise or removal is /budget's proposal.
  c.spend.current = [](int k) -> uint64_t {
    const spend::Figures f = spend::figures();
    return k == nimbus::orch::kFigDailyWarn ? f.dailyWarn
           : k == nimbus::orch::kFigMonthWarn ? f.monthWarn
           : k == nimbus::orch::kFigDailyCap  ? f.dayCap
                                              : f.monthCap;
  };
  c.spend.set = [](int k, uint64_t micro) {
    switch (k) {
      case nimbus::orch::kFigDailyWarn: return spend::setDailyWarnMicro(micro);
      case nimbus::orch::kFigMonthWarn: return spend::setMonthWarnMicro(micro);
      case nimbus::orch::kFigDailyCap: return spend::setDayCapMicro(micro);
      default: return spend::setLimitMicro(micro);
    }
  };
  c.spend.allowed = [](const std::string& chat) { return budget::changeAllowed(String(chat.c_str())); };
  c.spend.propose = [](const std::string& chat, bool day, uint64_t micro) {
    return budget::proposeFromAssistant(String(chat.c_str()), day, micro);
  };
  c.spend.applied = [](const std::string& chat, const std::string& what) {
    budget::noteAssistantChange(String(chat.c_str()), what);
  };
  // E2-SET1: every other setting through the classed table and the page's own writer; a You-confirm change is the
  // same /budget proposal as a cap; an applied one the same record and device line.
  c.settings.writer = settings::assistantWriter();
  c.settings.spoken = [](const std::string& chat) {
    return nimbus::orch::spendTurnSpoken(chat, telegram::inTelegramTurn(), telegram::turnIsVoiceNote());
  };
  c.settings.propose = [](const std::string& chat, const std::string& key, const std::string& value) {
    return budget::proposeSetting(String(chat.c_str()), key, value);
  };
  c.settings.applied = c.spend.applied;
  c.settings.outside = [] { return plain::dispatchTainted(); };
  plaindevice::registerDeviceFamilies(reg, h, c);
}

// models.list: the shared tool on a private registry (its own declaration stays engine 1's), reached
// under the same name with the engine-2 declaration.
void registerPlainModels(nimbus::orch::ToolRegistry& reg, const nimbus::orch::ModelsToolHandlers& mh) {
  static std::unique_ptr<nimbus::orch::ToolRegistry> inner;
  if (!inner) inner.reset(new nimbus::orch::ToolRegistry());
  nimbus::orch::registerModelsTool(*inner, mh);
  nimbus::orch::ToolRegistry* r = inner.get();
  plaindevice::bindDeclared(reg, "models.list", [r](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
    return r->dispatch("models.list", a, who);
  });
}

bool switchHead(const std::string& providerModel) {
  DeviceApplyDeps d;
  orchestrator::fillDeviceApplyDeps(d);
  return plaindevice::switchHeadWith(providerModel, d);
}

}  // namespace tools
}  // namespace agent
