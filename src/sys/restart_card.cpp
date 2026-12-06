#include "restart_card.h"

#include <Arduino.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <solide/storage.h>

#include "../agent/memory_subsystem.h"   // tryLock: the card lock
#include "errlog_fs.h"                   // setSuspended: the durable log's file closed, RAM only from here
#include "nimbus/sys/card_latch.h"       // usable: never a call to a held or closed card
#include "nimbus/sys/restart_quiesce.h"

namespace nimbus::sys {
namespace {

void (*s_before)() = nullptr;
volatile bool s_skipHeld = false;

void onRestart() {
  if (s_before) s_before();   // engine 2: held turns stored first (it takes the card lock and gives it back)
  esp_task_wdt_reset();       // the main loop is watched (8 s): 5 s above at most; below, only the lock wait is
                              // bounded (3 s), and the watchdog is fed again once the lock is had
  quiesceCardNow();
}

}  // namespace

void quiesceCardNow() {
  CardQuiesceOps o;
  o.mountedAtBoot = [] { return solide::storage::available() || agent::memory::cardAtBoot(); };
  o.cardUsable = [] { return solide::storage::available() && nimbus::card::usable(); };
  o.tryLock = [](uint32_t ms) {
    const bool had = agent::memory::tryLock(ms);
    if (had) esp_task_wdt_reset();   // E2-Z57: closing the files and the unmount get their own window
    return had;
  };
  o.closeFiles = [] { nimbus::errlog::setSuspended(true); };
  o.end = [] { solide::storage::end(); };
  const CardQuiesce r = quiesceCard(o);
  Serial.printf("restart: card %s\n", r == CardQuiesce::Done       ? "closed and idle"
                                      : r == CardQuiesce::LockBusy ? "busy past 3 s: left as it is"
                                                                   : "not mounted or not answering: no call");
  Serial.flush();
}

void installRestartHandler() {
  static bool done = false;
  if (!done) done = esp_register_shutdown_handler(onRestart) == ESP_OK;
}

void setBeforeRestart(void (*fn)()) { s_before = fn; }

void skipHeldStoreOnRestart() { s_skipHeld = true; }
bool heldStoreSkipped() { return s_skipHeld; }

}  // namespace nimbus::sys
