#include "schedule_device.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <time.h>

#include <new>

#include "fs_atomic.h"                       // agent::writeFileAtomic
#include "loops_subsystem.h"                 // the table, its lock and its clock math (engine-2 view)
#include "memory_subsystem.h"                // the card lock, dataFs, haveSd (a deleted routine's state)
#include "orchestrator_common.h"             // samePerson (E2-SML3)
#include "prefs_subsystem.h"                 // activeRuleTexts: the standing rules (E2-SAY1)
#include "telegram.h"                        // isAllowed - another chat an entry delivers to (G96)
#include "tx_store_device.h"                 // cardHeldFromBoot (E2-SAY1)
#include "nimbus/harness/plain/rails.h"      // dispatchShowsOutside (E2-SML3)
#include "nimbus/harness/plain/request.h"    // toolDecl, declSchema
#include "nimbus/harness/turn_memory.h"      // PsramFirstScope

namespace agent::scheduledev {

namespace orch = nimbus::orch;
namespace sch = nimbus::orch::schedule;

namespace {

constexpr char kSidecarPath[] = "/data/loops2.json";
constexpr char kUpkeepId[] = "dream";   // lib/harness dream.h kLoopId (an engine-1 file)

class DeviceHost : public sch::Host {
 public:
  void withTable(const std::function<void(std::vector<orch::LoopRecord>&)>& fn) override { loops::withTable(fn); }
  bool saveLoops(const std::vector<orch::LoopRecord>& v) override { return loops::saveTable(v); }
  bool readSidecar(std::string& out) override {
    out.clear();
    if (!flashMounted()) return false;
    if (!LittleFS.exists(kSidecarPath)) return true;
    File f = LittleFS.open(kSidecarPath, FILE_READ);
    if (!f) return false;
    String s = f.readString();
    f.close();
    out.assign(s.c_str(), s.length());
    return true;
  }
  bool writeSidecar(const std::string& json) override {
    LittleFS.mkdir("/data");
    return writeFileAtomic(kSidecarPath, json, "loops2", false);
  }
  sch::Clock clock() override { return sch::Clock{loops::wallClockValid(), (uint64_t)time(nullptr)}; }
  bool localToEpoch(const orch::CivilTime& c, uint64_t& out) override {
    out = loops::epochOfLocal(c);
    return out > 0;
  }
  orch::CivilTime epochToLocal(uint64_t e) override { return loops::localOf(e); }
  uint64_t nextRun(const orch::LoopRecord& l, uint64_t now) override { return loops::firstRun(l, now); }
  std::string newId(const std::vector<orch::LoopRecord>& v) override { return loops::freshId(v); }
  bool askFirst() override { return loops::wakeupsAskFirst(); }
  // Engine 1's nightly upkeep record is engine 1's own on engine 2 too (lane E2-SCHED): never listed or changed
  // by the tool, though engine 2 does not ensure (reserve) it at boot.
  bool reserved(const std::string& id) override { return id == kUpkeepId || loops::isReservedId(String(id.c_str())); }
  int maxCount() override { return loops::maxCount(); }
  uint32_t minIntervalSec() override { return loops::minIntervalSec(); }
  // G96 (E2-Z8): another chat an entry may deliver to: the device's own chats, or an allowed Telegram chat
  // (the delivery seam checks the allow-list again at each fire, as engine 1's loops do).
  bool chatAllowed(const std::string& chatId) override {
    const String c(chatId.c_str());
    return c == "web" || c == "voice" || telegram::isAllowed(c);
  }
  bool samePerson(const std::string& a, const std::string& b) override { return orchestrator::samePerson(a, b); }   // E2-SML3
  // E2-PAR1: the owner is told a record the assistant made or changed waits for him: engine 1's createLoop line in
  // sentence case (review par-rules-6; engine 1's own row is frozen in its model-text catalog, this one is owner-only).
  void waitsForOwner(const orch::LoopRecord& l) override {
    loops::alertOwner(l.id, "The assistant wants to schedule '" + l.name + "'. Reply /loop approve " + l.id +
                                " to allow it, or /loop deny " + l.id + ".");
  }
  // E2-SAY1: what the loops tick and the fire do with an entry (loops_subsystem.cpp checkDue, orchestrator_plain.cpp
  // fireEntry): a wake-up waits for the end of quiet hours, and a card held from boot counts as the switch off.
  sch::HostRules rules() override {
    sch::HostRules r;
    r.quietEnd = loops::quietHoursEndMinute();
    r.wakeupsWait = true;
    r.grants = loops::routineGrants() && !txdev::cardHeldFromBoot();
    r.runsPerDay = loops::maxRunsPerDay();
    r.standing = prefs::activeRuleTexts();
    return r;
  }
  // The card's state file and its temp, under the card lock (no card: nothing to remove).
  void forgetState(const std::string& id) override {
    memory::Lock g;
    fs::FS& fs = memory::haveSd() ? memory::dataFs() : static_cast<fs::FS&>(LittleFS);   // G13: the flash tier
    const std::string path = sch::statePath(id);
    fs.remove(path.c_str());
    fs.remove((path + sch::store::kTmpExt).c_str());
  }
};

DeviceHost& deviceHost() {
  static DeviceHost h;
  return h;
}

}  // namespace

sch::Host& host() { return deviceHost(); }

void forget(const std::string& id) { deviceHost().forgetState(id); }

void registerSchedule(orch::ToolRegistry& reg, orch::notes::OriginFn origin, ChatFn chat, HopsFn hops) {
  const auto* decl = agent::plain::toolDecl("schedule");
  if (!decl) return;
  orch::notes::OriginFn from =
      origin ? std::move(origin) : orch::notes::OriginFn([] { return orch::notes::Origin::Unattended; });
  reg.add(
      "schedule", decl->description,
      [from, chat, hops](ArduinoJson::JsonObjectConst args, const orch::Principal& p) {
        const PsramFirstScope psram;
        sch::CallCtx ctx;
        ctx.origin = from();
        ctx.ownerTurn = p.owner;   // E2-Z15 item 8: the owner's own turn may aim at another allowed chat
        ctx.chatId = chat ? chat() : std::string();
        ctx.hops = hops ? hops() : 0;   // G07: a wake-up's turn sets its next hop
        ctx.outside = agent::plain::dispatchShowsOutside();   // E2-SML3
        return sch::call(deviceHost(), args, ctx);   // a refused allocation is its error result
      },
      agent::plain::declSchema(*decl, false));
}

orch::FireOutcome fire(const orch::LoopFireRequest& req, const sch::FireBinding& b) {
  const PsramFirstScope psram;
  try {
    return sch::fire(deviceHost(), req, b, (uint64_t)time(nullptr));
  } catch (const std::bad_alloc&) {
    orch::FireOutcome o;
    o.deferred = true;   // never ran: not counted, tried again soon
    o.retryAfterSec = orch::kWakeupRetrySec;
    return o;
  }
}

}  // namespace agent::scheduledev
