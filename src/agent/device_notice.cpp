// device_notice.cpp - the one route of every message the device itself sends a person (lane E2-NTC1).
#include "device_notice.h"

#include "memory_subsystem.h"   // captureMessage: engine 1's row
#include "telegram.h"

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "freertos/FreeRTOS.h"
#include "nimbus/harness/plain/notices.h"
#include "nimbus/net/owner_notice.h"
#include "../sys/psram_static.h"
#include "../sys/agent_log.h"
#endif

namespace agent {
namespace notice {

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2

namespace {

// Notices raised on another task (the main loop's low battery, the OTA hook, a boot-time crash notice): eight slots
// of 1 KB in PSRAM, copied under the spinlock, sent and recorded on tg_poll.
constexpr size_t kSlots = 8, kTextBytes = 1024;
using Ring = plain::StagedNotices<kSlots, kTextBytes>;
Ring& s_ring = ::nimbus::psramStatic<Ring>();
Ring::Slot& s_out = ::nimbus::psramStatic<Ring::Slot>();   // tg_poll only: nothing large on its stack
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool s_staged = false;

// Off tg_poll: the notice waits in a slot ("" chat: the owner's, resolved on tg_poll), sent and recorded there (its
// time is the send's). The copy is the only work in the critical section (no allocation, no log).
bool stage(const char* chat, const String& text, bool block, bool outside, bool recordOnly = false) {
  portENTER_CRITICAL(&s_mux);
  const bool staged = s_ring.stage(chat, text.c_str(), outside, block, recordOnly);
  s_staged = true;
  portEXIT_CRITICAL(&s_mux);
  return staged;
}

}  // namespace

String ownerChat() { return telegram::ownerChat(); }
String ownerOr(Resolver) { return ownerChat(); }

bool toChat(const String& chatId, const String& text, bool block, bool outside) {
  if (!chatId.length() || !text.length()) return false;
  if (!telegram::onTurnTask()) return stage(chatId.c_str(), text, block, outside);
  // notice-route: the route itself: recorded below
  const bool queued = telegram::send(chatId, text, block);
  if (queued) record(chatId, text, "", outside);   // what the reply queue refused never reached the person
  return queued;
}

// No person on the list: the web page is the owner's (E2-SML2 Y4). Its own frame: the deepest way of the turn task runs
// through toOwner's.
__attribute__((noinline)) static bool toWeb(const String& text, bool outside) {
  if (!text.length()) return false;
  const nimbus::net::NoticeRoute r = nimbus::net::noticeRouteOf(std::string(), nimbus::net::OwnerNotice::Device);
  record(String(r.chat.c_str()), text, r.tag, outside);
  return true;
}

bool toOwner(const String& text, Resolver, bool block, bool outside) {
  if (!telegram::onTurnTask()) return stage("", text, block, outside);
  const String owner = ownerChat();
  return owner.length() ? toChat(owner, text, block, outside) : toWeb(text, outside);
}
bool reachesOwner(Resolver) { return true; }

void record(const String& chatId, const String& text, const char* own, bool outside) {
  if (!telegram::onTurnTask()) {   // another task's send: the record is made on tg_poll (the row tag is not kept)
    (void)stage(chatId.c_str(), text, false, outside, /*recordOnly=*/true);
    return;
  }
  orchestrator::recordNotice(chatId, text, own ? own : "", outside);
}

void recordRow(const String& chatId, const String& text, const char* own) { record(chatId, text, own, false); }

void drainStaged() {
  if (!s_staged) return;
  for (;;) {
    portENTER_CRITICAL(&s_mux);
    const bool got = s_ring.take(s_out);
    const uint32_t refused = s_ring.takeRefused();
    if (!s_ring.pending()) s_staged = false;
    portEXIT_CRITICAL(&s_mux);
    if (refused) alogf("notice: %u staged notice(s) refused: the slots were full", (unsigned)refused);
    if (!got) return;
    const String text(plain::stagedText(s_out.text, sizeof s_out.text).c_str());
    const String chat(s_out.chat);
    if (s_out.recordOnly) {
      record(chat.length() ? chat : ownerChat(), text, "", s_out.outside != 0);
      continue;
    }
    const bool sent = chat.length() ? toChat(chat, text, s_out.block != 0, s_out.outside != 0)
                                    : toOwner(text, nullptr, s_out.block != 0, s_out.outside != 0);
    if (!sent) alog("notice: a staged notice was not sent (reply queue full)");
  }
}

#else   // engine 1: the send only, to the site's own resolver, at once (its behavior before this lane)

String ownerChat() { return telegram::ownerChat(); }
String ownerOr(Resolver legacy) { return legacy ? legacy() : String(); }

bool toChat(const String& chatId, const String& text, bool block, bool) {
  return chatId.length() && telegram::send(chatId, text, block);
}

bool toOwner(const String& text, Resolver legacy, bool block, bool) {
  const String owner = legacy ? legacy() : String();
  return owner.length() && telegram::send(owner, text, block);
}
bool reachesOwner(Resolver legacy) { return legacy && legacy().length() > 0; }

void record(const String&, const String&, const char*, bool) {}
void recordRow(const String& chatId, const String& text, const char* own) {
  memory::captureMessage(chatId.c_str(), "assistant", nimbus::orch::MsgKind::Message, text, "", own);
}
void drainStaged() {}

#endif

}  // namespace notice
}  // namespace agent
