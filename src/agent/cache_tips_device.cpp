#include "cache_tips_device.h"

#include <Arduino.h>
#include <LittleFS.h>

#include <ctime>

#include "device_notice.h"     // notice::toOwner: sent and recorded in the owner's chat (E2-NTC1)
#include "engine_api.h"        // utcOffsetAt
#include "fs_atomic.h"
#include "orchestrator.h"      // firstAllowedChat: the route's engine-1 resolver argument
#include "store.h"             // e2Settings, resolvedOrchHost, orchModel
#include "nimbus/orch/spend_ceiling.h"   // kCeilingClockValid
#include "../sys/agent_log.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "cache_tips_device.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

namespace agent {
namespace cachetips {

namespace ct = nimbus::orch::cachetips;

namespace {

constexpr char kRecPath[] = "/data/cache_use.bin";
constexpr char kStatePath[] = "/data/cache_tips.txt";
constexpr uint32_t kFlushMs = 3600u * 1000u;

// tg_poll only, except g_shown (device.status may be built on another task: copied under the spinlock, formatted
// outside it).
ct::Ring g_ring;
ct::TipState g_state;
bool g_loaded = false, g_dirty = false, g_off = false;
uint32_t g_flushAt = 0, g_tickAt = 0, g_lastTurnEndMs = 0;
int64_t g_checked = 0;
struct Shown {
  uint8_t kind = 0;   // 0 no check this boot, 1 a check, 2 the switch off
  bool sent = false;
  int64_t day = 0;
  ct::Finding f;
};
portMUX_TYPE g_shownMux = portMUX_INITIALIZER_UNLOCKED;
Shown g_shown;

// A whole small file (binary: the records hold zero bytes), "" when missing or larger than the record file can be.
std::string readFile(const char* path) {
  File f = LittleFS.open(path, FILE_READ);
  std::string s;
  if (f && f.size() <= 4 + ct::kRecords * 20) {
    s.resize(f.size());
    s.resize(f.read((uint8_t*)&s[0], s.size()));
  }
  return s;
}

void ensureLoaded() {
  if (g_loaded || !flashMounted()) return;
  g_loaded = true;
  const std::string r = readFile(kRecPath), st = readFile(kStatePath);
  (void)g_ring.load(r.data(), r.size());   // a missing, short or foreign file: the fresh (empty) set
  g_state = ct::parseState(st.c_str());
}

void flush() {
  if (!g_dirty || !flashMounted()) return;
  g_flushAt = millis();
  if (writeFileAtomic(kRecPath, g_ring.file(), "tips")) g_dirty = false;
}

bool saveState(const ct::TipState& s) { return flashMounted() && writeFileAtomic(kStatePath, ct::stateText(s), "tips"); }

void show(const Shown& v) {
  portENTER_CRITICAL(&g_shownMux);
  g_shown = v;
  portEXIT_CRITICAL(&g_shownMux);
}

// device.status's dailyCheck (and the check's log line).
__attribute__((noinline)) void shownJson(const Shown& v, char* b, size_t n) {
  if (v.kind != 1) {
    strlcpy(b, v.kind ? "{\"off\":true}" : "null", n);
    return;
  }
  snprintf(b, n, "{\"day\":%lld,\"enough\":%d,\"turns\":%u,\"days\":%u,\"m5\":%llu,\"m60\":%llu,\"tip\":%u,\"sent\":%d}",
           (long long)v.day, v.f.enough, (unsigned)v.f.turns, (unsigned)v.f.days, (unsigned long long)v.f.month5,
           (unsigned long long)v.f.month60, (unsigned)v.f.tip, v.sent);
}

#ifdef NIMBUS_TEST
// The console's drill (requestDrill), queued from any task: copied under the spinlock, run on tg_poll.
portMUX_TYPE g_drillMux = portMUX_INITIALIZER_UNLOCKED;
uint16_t g_drillN = 0;
uint32_t g_drillGap = 0;
#endif

// The owner turned the check off: nothing kept, the record file deleted (privacy and flash wear).
void switchedOff() {
  if (g_off) return;
  g_off = true;
#ifdef NIMBUS_TEST
  portENTER_CRITICAL(&g_drillMux);
  g_drillN = 0;   // a drill queued while the switch is off never fires later
  portEXIT_CRITICAL(&g_drillMux);
#endif
  g_ring.recs.clear();
  g_dirty = false;
  if (flashMounted()) LittleFS.remove(kRecPath);   // false when there is none
  Shown v;
  v.kind = 2;
  show(v);
}

// The day's check: the finding; the tip sent through the notice route FIRST, the cool-off saved only once it went
// (a refused send uses nothing up; a restart between the two sends it once more: g_checked is RAM only, so the same day
// at the next quiet minute, about 10 minutes after the restart).
void check(uint64_t now, int64_t today, int32_t off, const nimbus::orch::tx::EngineSettings& set) {
  flush();
  const String host = store::resolvedOrchHost(), model = store::orchModel(host);
  ct::Check c;
  c.now = now;
  c.offsetMin = off;
  c.inForce = set.cacheMin;
  c.model = ct::modelTag(host.c_str(), model.c_str());
  const ct::Finding f = ct::analyze(g_ring.recs, c, nimbus::orch::priceOf(host.c_str(), model.c_str()).rate);
  ct::Day d = ct::decide(g_state, today, set.cacheMin, notice::reachesOwner(orchestrator::firstAllowedChat), f);
  const bool sent = d.send && notice::toOwner(String(ct::tipText(f).c_str()), orchestrator::firstAllowedChat);
  if (d.send && !sent) d = ct::decide(g_state, today, set.cacheMin, false, f);   // nothing used up
  if (d.save) {
    g_state = d.next;   // RAM first: this boot never sends twice; a failed write is logged by writeFileAtomic
    (void)saveState(d.next);
  }
  Shown v;
  v.kind = 1;
  v.sent = sent;
  v.day = today;
  v.f = f;
  show(v);
  char b[160];
  shownJson(v, b, sizeof b);
  alogf("tips: daily check %s", b);
}

#ifdef NIMBUS_TEST

void runDrill(uint64_t now, int64_t today, int32_t off) {
  portENTER_CRITICAL(&g_drillMux);
  const uint16_t n = g_drillN;
  const uint32_t gap = g_drillGap;
  g_drillN = 0;
  portEXIT_CRITICAL(&g_drillMux);
  if (!n) return;
  const String host = store::resolvedOrchHost();
  const bool hour = store::e2Settings().cacheMin == 60;
  const uint16_t per = (uint16_t)((n + 2) / 3);   // three local days, the last ending now
  const uint64_t base = now - 2 * 86400 - (uint64_t)per * (gap + 20) - 60;
  for (uint16_t k = 0; k < n; k++) {
    ct::TurnOf t;
    t.chat = ct::hash32(notice::ownerChat().c_str());
    t.model = ct::modelTag(host.c_str(), store::orchModel(host).c_str());
    t.start = base + (uint64_t)(k / per) * 86400 + (uint64_t)(k % per) * (gap + 20);
    t.durS = 20;
    t.anthropicWire = t.answered = t.person = true;
    t.firstPrefix = 40000;
    t.firstRead = k % per && gap <= (hour ? ct::kHourWarmS : ct::kWarmS) ? 39000 : 0;
    t.firstHour = hour;
    ct::Rec r;
    if (ct::makeRec(t, r)) g_ring.add(r);
  }
  g_dirty = true;
  alogf("tips: drill recorded %u turns %us apart", (unsigned)n, (unsigned)gap);
  check(now, today, off, store::e2Settings());
}
#endif

}  // namespace

void noteTurn(const ct::TurnOf& t) {
  g_lastTurnEndMs = millis() | 1u;
  ct::Rec r;
  if (g_off || !ct::makeRec(t, r)) return;
  ensureLoaded();
  g_ring.add(r);
  g_dirty = true;
}

void tick(bool inTurn) {
  const uint32_t ms = millis();
  if ((int32_t)(ms - g_tickAt) < 0) return;
  g_tickAt = ms + 60000;
  const nimbus::orch::tx::EngineSettings set = store::e2Settings();
  if (!set.suggest) return switchedOff();
  if (g_off) show(Shown());
  g_off = false;
  ensureLoaded();
  if (!g_loaded) return;
  if (g_dirty && ms - g_flushAt >= kFlushMs) flush();
  const time_t now = time(nullptr);
  const int32_t off = orchestrator::utcOffsetAt((uint32_t)now);
  const uint32_t local = (uint32_t)now + (uint32_t)(off * 60);   // the local clock (valid epochs: no wrap before 2106)
  const int64_t today = local / 86400;
#ifdef NIMBUS_TEST
  if (!inTurn && now >= nimbus::orch::kCeilingClockValid) runDrill((uint64_t)now, today, off);
#endif
  const uint16_t minute = (uint16_t)(local % 86400 / 60);
  // The boot counts as activity: no check in the first quiet window after it.
  const uint32_t quiet = ms - g_lastTurnEndMs;
  if (!ct::dueNow((uint64_t)now, minute, today, g_checked, inTurn, quiet)) return;
  g_checked = today;   // once a day, sent or not; a refused send or a failed write used nothing up
  check((uint64_t)now, today, off, set);
}

void statusJson(char* out, size_t n) {
  portENTER_CRITICAL(&g_shownMux);
  const Shown v = g_shown;
  portEXIT_CRITICAL(&g_shownMux);
  shownJson(v, out, n);
}

#ifdef NIMBUS_TEST
const char* requestDrill(uint16_t n, uint32_t gapS) {
  portENTER_CRITICAL(&g_drillMux);
  const bool fresh = !g_drillN;
  if (fresh) {
    g_drillN = n ? n : 1;
    g_drillGap = gapS;
  }
  portEXIT_CRITICAL(&g_drillMux);
  return fresh ? "CACHETIPS queued (the turn task records and checks; its tips: lines follow)" : "CACHETIPS already queued";
}
#endif

}  // namespace cachetips
}  // namespace agent
