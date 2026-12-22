#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "nimbus/orch/provider_caps.h"
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/spend_hold.h"   // the running turn's figures wait for its end (lane E2-LAT2)

// spend_ceiling_store - the device side of the monthly spend limits (the pure rules live
// in lib/core nimbus/orch/spend_ceiling.h and provider_caps.h).
//
// One flash file, /data/spend_ceiling.txt, written atomically (fs_atomic), never NVS:
// the overall ceiling the owner set (or off), this month's count, each provider's count
// against the monthly limit the owner set for it (the usage ledger's budget cents),
// today's count against the owner's daily warning, the open freeze episodes and the
// notices they already sent. A full settings store changes nothing here; a failed write
// keeps the RAM state (the freezes still hold) and retries once a minute.
//
// Loaded lazily once the file area is mounted (Orchestrator mode). The first load on a
// device with no file is the first boot on this release: a device that already spent
// (its usage ledger has history) starts this month's counts from the ledger's estimates
// and owes the owner one notice (naming its provider limits when it has any). With no
// clock yet (a new device before its first time sync) the counts load anyway, into a
// provisional month with the ceiling enforced at once; the ledger's part, which needs
// the date, is added when the clock is set (fail-closed: once the file area is mounted,
// the clock never opens a window with no ceiling).
//
// Thread-safe: the turn task commits spend, the web task edits the limits and reads the
// state, the Telegram poll task (orchTick) rolls the periods and pumps the notices, and
// the main loop only reads the lock-free screen line.

namespace agent {
namespace spend {

// Installs the paid-call gate, the pending sink, the seam meter's sink and the park
// listener. Once at boot, before any turn can run.
void install();

// The overall gate's answer (installed with nimbus::orch::installSpendFreeze): the
// stored count plus the turn in flight at or over the overall ceiling (never while it
// is off). Every report also hands each provider's freeze to the park. RAM only, cheap.
bool frozen();

// One provider's share of a committed spend (micro-USD).
struct Part {
  const char* provider;
  uint64_t micro;
};
// A turn's (or a fold's, or a paid call's) whole spend by provider. `turn`: it ends the
// turn in flight, so its pending part is replaced by this committed total.
void commit(const Part* parts, size_t n, bool turn);
// A billed round of the turn in flight on `host` (nimbus::orch::notePendingUsage's sink).
void addPending(const char* host, uint64_t micro);
// Lane E2-LAT2: whether the spend files wait for the running turn's end (store::TurnFigures opens it), and the write
// of what waited: the limits file, a running turn's billed rounds in its counts. A no-op when nothing waits.
nimbus::orch::SpendHold& hold();
void writeHeld();
void writeHeldWithin(uint32_t ms);   // skipped when another task keeps the state longer than that (a planned restart)

// The owner's overall ceiling (0 = off). setLimitMicro answers false when the file could
// not be written (nothing changed: the route answers 507).
uint64_t limitMicro();
// Lane E2-Z41: the ceiling in force (0 when the overall ceiling is off): what bounds a turn's spend cap.
uint64_t ceilingInForceMicro();
bool     setLimitMicro(uint64_t micro);
// The owner's daily warning (0 = the default per-provider rule); false when not stored.
bool     setDailyWarnMicro(uint64_t micro);
// The daily warning, lock-free (the default rule's check reads it on every turn).
uint64_t dailyWarnMicro();
#if NIMBUS_SPEND_FIGURES
// Lane E2-SPD1 (engine 2): the owner's daily cap (0 = none; at it every paid call stops
// until the local day changes) and monthly warning (0 = the built-in 80 percent warning of
// the ceiling); false when not stored (nothing changed).
bool     setDayCapMicro(uint64_t micro);
bool     setMonthWarnMicro(uint64_t micro);
// The four figures as they stand (micro-USD): monthCap is the ceiling in force (0 = off).
struct Figures {
  bool     loaded = false;
  uint64_t dailyWarn = 0, monthWarn = 0, dayCap = 0, monthCap = 0;
};
Figures  figures();
#endif
// The owner changed a provider's budget: re-read the limits (a raised one lifts at once).
void capsChanged();
// Whether `provider` is at its monthly dollar limit, lock-free (the park's provider-limit
// cause). `known` is false until the limits file has loaded: the caller then falls back to
// the usage ledger's own estimate (fail-closed).
bool providerAtLimit(const char* provider, bool& known);

// Once a minute from the Telegram poll task (never the watched main loop: it writes the
// file): the period and day rollovers, the limits re-read, and a pending write's retry.
void tick();

// The notice pump (the Telegram poll task). nextNotice fills `text` with the first notice
// owed on `ch` and returns what it is; delivered() marks it sent once the channel took it.
struct Owed {
  nimbus::orch::SpendCeiling::Notice global = nimbus::orch::SpendCeiling::Notice::None;
  nimbus::orch::ProviderCaps::Owed provider;
  bool daily = false;
  nimbus::orch::FigureNotice figure = nimbus::orch::FigureNotice::None;   // lane E2-SPD1 (engine 2)
  bool unread = false;   // lane E2-SPD1: the spend file would not open: the figures are not applied
  bool any() const {
    return global != nimbus::orch::SpendCeiling::Notice::None ||
           provider.kind != nimbus::orch::ProviderCaps::Owed::None || daily
#if NIMBUS_SPEND_FIGURES
           || figure != nimbus::orch::FigureNotice::None || unread
#endif
        ;
  }
};
Owed nextNotice(nimbus::orch::NoticeChannel ch, std::string& text);
void delivered(nimbus::orch::NoticeChannel ch, const Owed& owed);

// The device screen's line while the overall ceiling holds: the title ("" when not
// frozen) and its detail. Lock-free (the watched main loop calls it every frame).
std::string screenLine(std::string& detail);

// Lane QW4: the short reply owed to a message on `chatId` that just finished: "" unless
// `chatId` is a Telegram chat, the overall ceiling holds and nothing was sent to it while
// the message was handled (`answered`). The notice pump says it once per pause; this
// answers every message the pause leaves unanswered, so a lost notice never leaves the
// bot silent.
std::string frozenReplyFor(const std::string& chatId, bool answered, bool owner);

// The state for /api/state and /api/orch: {"limitCents":..,"spentCents":..,"frozen":..,
// "ownerSet":..,"active":..,"month":..,"resetsOn":"..","saved":..,"loaded":..,
// "dailyWarnCents":..,"todayCents":..,"providers":[{"p":..,"capCents":..,"spentCents":..,
// "frozen":..,"resetsOn":".."}]}. Empty on the web task while a commit holds the state
// across its flash write (nimbus/sys/web_guard.h): the caller serves its last answer.
std::string stateJson();
// The setup wizard line (defaults and the ceiling, plain words); empty like stateJson.
std::string setupText();

#if defined(NIMBUS_NATIVE)
// Lane E2-SPD1: the host test of this store (test/test_spend_store): its system clock (epoch seconds, 0 = not set),
// a restart (RAM state gone, the file kept) and today's count.
void testSetClock(int64_t epoch);
void testRestart();
uint64_t testDaySpent();
#endif

// Test builds: seed the counts (the bench SPENDSET verb). Not in production images.
#if defined(NIMBUS_TEST)
void testSetSpent(uint64_t micro);
void testSetProviderSpent(const char* provider, uint64_t micro);
void testSetDaySpent(uint64_t micro);
std::string testFileText();   // lane E2-SPD1: /data/spend_ceiling.txt as stored ("" none)
#endif

}  // namespace spend
}  // namespace agent
