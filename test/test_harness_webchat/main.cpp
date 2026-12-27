#include <unity.h>

#include <ArduinoJson.h>

#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "nimbus/harness/apply.h"
#include "nimbus/harness/voice_panel.h"
#include "nimbus/harness/web_chat.h"
#include "nimbus/orch/media_label.h"
#include "nimbus/orch/msg_batch.h"

// CUM-482 / CUM-507 suite - per-turn web chat reply pairing, host-tested.
//
// The field bug: GET /api/chat served ONE slot that every delivery to chat "web"
// overwrote. A research turn's synthesis (delivered minutes later, between turns)
// was handed to the NEXT turn's first poll; a failover notice or an "On it." ack
// took the reply's place; off by one from then on. These tests drive the device's
// real pairing book and the real /api/chat route bodies (the device handlers are
// thin adapters over agent::chatPostJson / agent::chatGetJson).

using agent::WebChatBook;
using State = agent::WebChatBook::State;

void setUp() {}
void tearDown() {}

// ---- the device flow, as the book sees it -----------------------------------
// POST books + injects; tg_poll begins the turn with the (possibly batched)
// text, the turn delivers, the turn ends. Deliveries outside begin/end are async.
static std::string post(WebChatBook& b, const std::string& text, uint32_t now = 1000) {
  return b.open(text, now);
}

static JsonDocument parse(const std::string& body) {
  JsonDocument d;
  TEST_ASSERT_TRUE_MESSAGE(deserializeJson(d, body) == DeserializationError::Ok, body.c_str());
  return d;
}

// GET /api/chat?turn=<id> through the real route body, wired to the book.
static JsonDocument getTurn(WebChatBook& b, const std::string& id, uint32_t now = 2000) {
  agent::ChatGetRequest rq;
  rq.hasTurn = true;
  rq.turn = id;
  agent::ChatGetDeps deps;
  deps.view = [&b, now](const std::string& t) { return b.view(t, now); };
  deps.activity = [&b](uint32_t& a, int& busy) { a = b.asyncSeq(); busy = 0; };
  return parse(agent::chatGetJson(rq, deps));
}

// ---- the DoD harness test ---------------------------------------------------

// "A delivery between two turns is not returned for the second turn" - the exact
// CUM-482 field sequence: a research turn replies at once, its synthesis lands
// minutes later with nobody polling, then the follow-up is sent and polled.
static void test_delivery_between_two_turns_is_not_the_second_turns_reply() {
  WebChatBook b(7);
  const std::string t1 = post(b, "research EU timber-frame fire rules, cite sources");
  TEST_ASSERT_EQUAL(1, b.begin("research EU timber-frame fire rules, cite sources"));
  b.deliver("I've started a multi-source review.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("I've started a multi-source review.",
                           getTurn(b, t1)["reply"].as<std::string>().c_str());

  const uint32_t asyncBefore = b.asyncSeq();
  b.deliver("## EU timber-frame fire rules - 3-storey residential ...");   // the synthesis
  TEST_ASSERT_EQUAL_UINT32(asyncBefore + 1, b.asyncSeq());

  const std::string t2 = post(b, "On the Germany row: which document sets that 7 m threshold?");
  // The first poll (1.5 s after POST, the turn not yet started): pending, and
  // NEVER the synthesis that is sitting in the old slot.
  JsonDocument first = getTurn(b, t2);
  TEST_ASSERT_TRUE(first["pending"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", first["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL(1, b.begin("On the Germany row: which document sets that 7 m threshold?"));
  JsonDocument mid = getTurn(b, t2);
  TEST_ASSERT_TRUE(mid["pending"].as<bool>());
  b.deliver("The 7 m threshold comes from section 2(3) of the Musterbauordnung.");
  b.end();
  JsonDocument ans = getTurn(b, t2);
  TEST_ASSERT_FALSE(ans["pending"].as<bool>());
  TEST_ASSERT_TRUE(ans["done"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("The 7 m threshold comes from section 2(3) of the Musterbauordnung.",
                           ans["reply"].as<std::string>().c_str());
  // ...and the first turn's answer is untouched by everything after it.
  TEST_ASSERT_EQUAL_STRING("I've started a multi-source review.",
                           getTurn(b, t1)["reply"].as<std::string>().c_str());
}

// CUM-507: a failover notice delivered mid-turn rides the turn's OWN reply, ahead
// of the answer - it is never the whole reply, and never the next turn's.
static void test_failover_notice_rides_its_own_turn() {
  WebChatBook b(1);
  const std::string t1 = post(b, "blue carbon vs green carbon, two sentences?");
  b.begin("blue carbon vs green carbon, two sentences?");
  b.deliver("zai is unavailable - switching to openai.");
  TEST_ASSERT_TRUE_MESSAGE(getTurn(b, t1)["pending"].as<bool>(),
                           "an interim notice must not end the poll");
  b.deliver("Blue carbon is stored by coastal ecosystems; green carbon by land plants.");
  b.end();
  TEST_ASSERT_EQUAL_STRING(
      "zai is unavailable - switching to openai.\n\n"
      "Blue carbon is stored by coastal ecosystems; green carbon by land plants.",
      getTurn(b, t1)["reply"].as<std::string>().c_str());
  const std::string t2 = post(b, "home address of Karim Benali?");
  b.begin("home address of Karim Benali?");
  b.deliver("I can't help find someone's home address.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("I can't help find someone's home address.",
                           getTurn(b, t2)["reply"].as<std::string>().c_str());
}

// CUM-507: spawn acks ("On it.") are delivered by the job pump AFTER the head
// turn ends - async, so they are in neither the head turn's reply nor the next.
static void test_spawn_acks_after_the_turn_are_async() {
  WebChatBook b(2);
  const std::string t1 = post(b, "research the apostolaki method");
  b.begin("research the apostolaki method");
  b.deliver("Starting two researchers.");
  b.end();
  const uint32_t a0 = b.asyncSeq();
  b.deliver("On it.  [apostolaki-method \xC2\xB7 openai/gpt-5.6]");
  b.deliver("On it.  [field-notes \xC2\xB7 openai/gpt-5.6]");
  TEST_ASSERT_EQUAL_UINT32(a0 + 2, b.asyncSeq());
  TEST_ASSERT_EQUAL_STRING("Starting two researchers.",
                           getTurn(b, t1)["reply"].as<std::string>().c_str());
  const std::string t2 = post(b, "thanks");
  b.begin("thanks");
  b.deliver("You're welcome.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("You're welcome.", getTurn(b, t2)["reply"].as<std::string>().c_str());
}

// A turn that only started sub-agents delivers nothing: it is DONE with an empty
// reply (the page drops its placeholder), never pending forever and never filled
// by the acks that follow.
static void test_spawn_only_turn_is_done_with_no_reply() {
  WebChatBook b(3);
  const std::string t1 = post(b, "spawn three researchers");
  b.begin("spawn three researchers");
  b.end();
  b.deliver("On it.  [r1 \xC2\xB7 openai/gpt-5.6]");
  JsonDocument d = getTurn(b, t1);
  TEST_ASSERT_TRUE(d["done"].as<bool>());
  TEST_ASSERT_FALSE(d["pending"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", d["reply"].as<std::string>().c_str());
}

// ---- turn claiming ----------------------------------------------------------

// CUM-398 folds a burst of POSTs into ONE turn (the real batcher's render): the
// turn claims every booked POST it answers and they share its reply.
static void test_batched_posts_share_one_turn() {
  WebChatBook b(4);
  const std::string a = post(b, "first thought");
  const std::string c = post(b, "second thought");
  nimbus::orch::MessageBatcher mb;
  mb.add("web", "web", "first thought");
  mb.add("web", "web", "second thought");
  const auto rendered = mb.render(0);
  const std::string turnText(rendered.data(), rendered.size());
  TEST_ASSERT_EQUAL(2, b.begin(turnText));
  b.deliver("Both noted.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("Both noted.", getTurn(b, a)["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL_STRING("Both noted.", getTurn(b, c)["reply"].as<std::string>().c_str());
}

// One message that hit a batch cap renders "Message 1 of 1 ... (More messages
// ...)" - still claimed (the batch header must not hide it).
static void test_capped_single_message_is_claimed() {
  WebChatBook b(5);
  const std::string a = post(b, "only one");
  TEST_ASSERT_EQUAL(1, b.begin("Message 1 of 1 from web:\nonly one\n\n(More messages from this "
                               "chat are waiting and will be handled next.)"));
  b.deliver("ok");
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, a)["done"].as<bool>());
}

// Identical texts posted twice are two turns, answered in order - the first turn
// claims exactly one booking.
static void test_identical_texts_pair_in_order() {
  WebChatBook b(6);
  const std::string a = post(b, "hi");
  const std::string c = post(b, "hi");
  TEST_ASSERT_EQUAL(1, b.begin("hi"));
  b.deliver("hello 1");
  b.end();
  TEST_ASSERT_EQUAL(1, b.begin("hi"));
  b.deliver("hello 2");
  b.end();
  TEST_ASSERT_EQUAL_STRING("hello 1", getTurn(b, a)["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL_STRING("hello 2", getTurn(b, c)["reply"].as<std::string>().c_str());
}

// A short message is matched WHOLE, never as a prefix: a booking of "hi" is not
// claimed by a turn for "hi there" (in a batch, the same rule per message block).
static void test_short_message_never_matches_as_a_prefix() {
  WebChatBook b(15);
  const std::string hi = post(b, "hi");
  TEST_ASSERT_EQUAL(0, b.begin("hi there"));
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, hi)["pending"].as<bool>());
  TEST_ASSERT_EQUAL(0, b.begin("Message 1 of 2 from web:\nhi there\n\nMessage 2 of 2 from web:\nok"));
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, hi)["pending"].as<bool>());
  TEST_ASSERT_EQUAL(1, b.begin("Message 1 of 2 from web:\nhi\n\nMessage 2 of 2 from web:\nok"));
}

// A single message that merely starts like a batch header is still one message
// (prism logic lens): it claims its booking instead of stranding its tab.
static void test_message_that_looks_like_a_batch_header_is_claimed() {
  WebChatBook b(17);
  const std::string text = "Message 1 of 3 from the site report: the slab cracked";
  const std::string a = post(b, text);
  TEST_ASSERT_EQUAL(1, b.begin(text));
  b.deliver("noted");
  b.end();
  TEST_ASSERT_EQUAL_STRING("noted", getTurn(b, a)["reply"].as<std::string>().c_str());
}

// The inbound queue carries C strings, so a message with an embedded NUL reaches
// the turn cut at it - the booking must match that, not the full text.
static void test_message_with_an_embedded_nul_is_claimed() {
  WebChatBook b(18);
  const std::string text = std::string("before") + '\0' + "after";
  const std::string a = post(b, text);
  TEST_ASSERT_EQUAL(1, b.begin("before"));
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, a)["done"].as<bool>());
}

// A turn nobody booked (a test inject on chat "web"): its deliveries are async,
// no booked turn is touched.
static void test_unbooked_turn_is_async_and_touches_nothing() {
  WebChatBook b(8);
  const std::string a = post(b, "booked message");
  const uint32_t a0 = b.asyncSeq();
  TEST_ASSERT_EQUAL(0, b.begin("an injected test turn"));
  b.deliver("injected reply");
  b.end();
  TEST_ASSERT_EQUAL_UINT32(a0 + 1, b.asyncSeq());
  TEST_ASSERT_TRUE(getTurn(b, a)["pending"].as<bool>());
}

// A booked message that never ran (lost) is answered empty once a LATER booking
// starts, so its client stops waiting instead of polling for 13 minutes.
static void test_lost_booking_is_answered_empty() {
  WebChatBook b(9);
  const std::string lost = post(b, "this one was lost");
  const std::string next = post(b, "this one ran");
  TEST_ASSERT_EQUAL(1, b.begin("this one ran"));
  JsonDocument d = getTurn(b, lost);
  TEST_ASSERT_TRUE(d["done"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", d["reply"].as<std::string>().c_str());
  TEST_ASSERT_TRUE(getTurn(b, next)["pending"].as<bool>());
}

// Two long messages sharing their first kProbeBytes still pair correctly: the
// device books and injects under one lock, so turns run in booking order and
// each claims the OLDEST matching booking - its own.
static void test_long_messages_with_a_shared_prefix_pair_in_order() {
  WebChatBook b(16);
  const std::string head(300, 'L');
  const std::string a = post(b, head + " first tail");
  const std::string c = post(b, head + " second tail");
  TEST_ASSERT_EQUAL(1, b.begin(head + " first tail"));
  b.deliver("answer to the first");
  b.end();
  TEST_ASSERT_EQUAL(1, b.begin(head + " second tail"));
  b.deliver("answer to the second");
  b.end();
  TEST_ASSERT_EQUAL_STRING("answer to the first", getTurn(b, a)["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL_STRING("answer to the second", getTurn(b, c)["reply"].as<std::string>().c_str());
}

// Long messages are recognized by their prefix (the inbound queue carries 4 KB).
static void test_long_message_matches_by_prefix() {
  WebChatBook b(10);
  const std::string longText(6000, 'q');
  const std::string a = post(b, longText);
  TEST_ASSERT_EQUAL(1, b.begin(longText.substr(0, 4096)));
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, a)["done"].as<bool>());
}

// ---- bounds, ids, expiry ----------------------------------------------------

static void test_unknown_and_expired_turns_are_gone() {
  WebChatBook b(11);
  TEST_ASSERT_TRUE(getTurn(b, "w00000000")["gone"].as<bool>());
  const std::string a = post(b, "never started", 1000);
  TEST_ASSERT_TRUE(getTurn(b, a, 1000 + WebChatBook::kQueuedMaxMs)["pending"].as<bool>());
  TEST_ASSERT_TRUE(getTurn(b, a, 1001 + WebChatBook::kQueuedMaxMs)["gone"].as<bool>());
}

static void test_book_is_bounded_and_refuses_only_when_all_live() {
  WebChatBook b(12);
  std::vector<std::string> ids;
  for (size_t i = 0; i < WebChatBook::kMaxTurns; i++)
    ids.push_back(post(b, "m" + std::to_string(i)));
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", post(b, "one too many").c_str(),
                                   "a book full of unanswered turns refuses (route says busy)");
  TEST_ASSERT_EQUAL(1, b.begin("m0"));
  b.deliver("r0");
  b.end();
  const std::string fresh = post(b, "room now");   // evicts the oldest ANSWERED turn
  TEST_ASSERT_FALSE(fresh.empty());
  TEST_ASSERT_TRUE(getTurn(b, ids[0])["gone"].as<bool>());
  TEST_ASSERT_TRUE(getTurn(b, ids[1])["pending"].as<bool>());   // live turns are kept
  // Queued turns whose clients gave up long ago make room too.
  WebChatBook e(13);
  for (size_t i = 0; i < WebChatBook::kMaxTurns; i++) post(e, "s" + std::to_string(i), 1000);
  TEST_ASSERT_FALSE(e.open("late", 1001 + WebChatBook::kQueuedMaxMs).empty());
}

static void test_cancel_forgets_a_booking() {
  WebChatBook b(14);
  const std::string a = post(b, "inject failed");
  b.cancel(a);
  TEST_ASSERT_TRUE(getTurn(b, a)["gone"].as<bool>());
  TEST_ASSERT_EQUAL(0, b.begin("inject failed"));   // nothing left to claim
}

// Turn ids are unique within a boot and seeded per boot, so a client still
// polling an id from before a restart can never read a new turn's reply.
static void test_turn_ids_unique_and_seeded() {
  WebChatBook b(0x1000), c(0x2000);
  std::set<std::string> seen;
  for (int i = 0; i < 50; i++) {
    const std::string id = b.open("x" + std::to_string(i), 1000);
    TEST_ASSERT_TRUE(seen.insert(id).second);
    b.begin("x" + std::to_string(i));
    b.end();
  }
  TEST_ASSERT_TRUE(seen.count(c.open("x0", 1000)) == 0);
}

// ---- gate W2 #1 (CUM-505 x CUM-482): a routine's reply reaches the open page --
// The merged tree skipped the web sink for a routine's reply (`firing()` early
// return), so the book never counted it: the reminder sat in history and the open
// page, which re-renders only when the async counter moves, never showed it. The
// device's chat "web" sink is orchSendSink -> agent::deliverToWebChat plus the
// legacy single slot; this rig is that branch verbatim.
struct WebSink {
  WebChatBook& book;
  bool routine = false;          // loops::firing(): a loop's scheduled turn is running
  int busy = 0;                  // the turn tail: turnInFlight + active jobs
  agent::WebLegacySlot slot;     // the device's g_webSlot: the real product class
  explicit WebSink(WebChatBook& b) : book(b) {}
  void send(const std::string& text) {
    if (agent::deliverToWebChat(book, text, routine)) slot.deliver(text);
  }
  // GET /api/chat with no turn id (legacy clients): the device's chatPoll hook
  // verbatim - the slot's own read rule decides whether this poll retires the
  // reply (only when the device is idle, bench F03).
  JsonDocument legacyPoll() {
    agent::ChatGetRequest rq;
    agent::ChatGetDeps deps;
    deps.legacyPoll = [this] { return slot.poll(busy == 0); };
    deps.legacyPending = [] { return false; };
    return parse(agent::chatGetJson(rq, deps));
  }
};

struct HistoryRow {
  std::string chat, text;
};

// GET /api/chat?watch=1 through the real route body: what the page's watcher reads.
static uint32_t watchAsync(WebChatBook& b) {
  agent::ChatGetRequest rq;
  rq.watch = true;
  agent::ChatGetDeps deps;
  deps.activity = [&b](uint32_t& a, int& busy) { a = b.asyncSeq(); busy = 0; };
  return parse(agent::chatGetJson(rq, deps))["async"].as<uint32_t>();
}

// The device's apply wiring for a scheduled turn's reply: delivered through the
// sink, captured to history, and no fabricated "Done." while a loop fires.
static agent::ApplyDeps routineApplyDeps(WebSink& sink, std::vector<HistoryRow>& history) {
  agent::ApplyDeps d;
  d.deliver = [&sink](const std::string& chat, const std::string& text) {
    if (chat == "web") sink.send(text);
  };
  d.captureAssistant = [&history](const std::string& chat, const std::string& text) {
    history.push_back({chat, text});
  };
  d.turnComplete = [&sink](const std::string& chat) {
    if (!sink.routine && chat == "web") sink.send("Done.");
  };
  return d;
}

// The DoD sequence: a reminder made from the web chat fires minutes later with no
// web turn running. Its reply is in history AND bumps the async counter the page
// watches; the legacy slot stays empty; the owner's next question's first poll is
// still empty, and its answer is only its own.
static void test_routine_reply_is_async_captured_and_never_a_turns_reply() {
  WebChatBook b(21);
  WebSink sink(b);
  std::vector<HistoryRow> history;
  const agent::ApplyDeps d = routineApplyDeps(sink, history);

  const std::string t1 = post(b, "/remind 2m take the pizza out");
  b.begin("/remind 2m take the pizza out");
  sink.send("Reminder set for 19:42.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("Reminder set for 19:42.", getTurn(b, t1)["reply"].as<std::string>().c_str());
  sink.busy = 0;
  sink.legacyPoll();            // that turn's legacy client read its answer (idle: consumed)

  // T+2 min: the loop fires on tg_poll (inTurn_ is false - checkDue never runs
  // inside a turn) and the scheduled turn replies to chat "web".
  const uint32_t before = watchAsync(b);
  sink.routine = true;
  nimbus::orch::Turn t;
  t.reply = "Time to take the pizza out.";
  agent::ApplyState st;
  st.scheduledTurn = true;
  bool spawned = false;
  agent::applyTurn(t, "web", d, st, spawned);
  sink.routine = false;

  TEST_ASSERT_EQUAL_UINT32_MESSAGE(before + 1, watchAsync(b),
                                   "the open page's watcher saw no change: the reminder stays unseen");
  TEST_ASSERT_EQUAL(1, (int)history.size());
  TEST_ASSERT_EQUAL_STRING("web", history[0].chat.c_str());
  TEST_ASSERT_EQUAL_STRING("Time to take the pizza out.", history[0].text.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", sink.legacyPoll()["reply"].as<std::string>().c_str(),
                                   "a routine must never sit in the legacy slot");

  // The owner's next question: the first poll is empty and pending, and the
  // answer carries only this turn's reply.
  const std::string t2 = post(b, "thanks, is the oven off?");
  JsonDocument first = getTurn(b, t2);
  TEST_ASSERT_TRUE(first["pending"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", first["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL(1, b.begin("thanks, is the oven off?"));
  sink.send("I can't see the oven, but I can remind you to check it.");
  b.end();
  TEST_ASSERT_EQUAL_STRING("I can't see the oven, but I can remind you to check it.",
                           getTurn(b, t2)["reply"].as<std::string>().c_str());
  TEST_ASSERT_EQUAL_STRING("I can't see the oven, but I can remind you to check it.",
                           sink.legacyPoll()["reply"].as<std::string>().c_str());
}

// Class guard over every (routine, in-turn) pair: a routine's delivery is async
// whatever is running - never a turn's reply, never the legacy slot - while every
// other delivery keeps its CUM-482 behavior (a turn's reply inside a turn, async
// between turns) and still fills the legacy slot for no-turn-id clients.
static void test_web_delivery_routing_over_every_case() {
  for (bool routine : {false, true}) {
    for (bool inTurn : {false, true}) {
      WebChatBook b(30);
      WebSink sink(b);
      const std::string id = post(b, "q");
      if (inTurn) TEST_ASSERT_EQUAL(1, b.begin("q"));
      const uint32_t a0 = b.asyncSeq();
      sink.routine = routine;
      sink.send("the delivery");
      const bool asAsync = routine || !inTurn;
      TEST_ASSERT_EQUAL_UINT32(a0 + (asAsync ? 1 : 0), b.asyncSeq());
      TEST_ASSERT_EQUAL(!routine, sink.slot.pending());
      if (inTurn) {
        b.end();
        TEST_ASSERT_EQUAL_STRING(routine ? "" : "the delivery",
                                 getTurn(b, id)["reply"].as<std::string>().c_str());
      }
      sink.send("");   // an empty delivery never moves anything
      TEST_ASSERT_EQUAL_UINT32(a0 + (asAsync ? 1 : 0), b.asyncSeq());
    }
  }
}

// ---- bench F03 (v4.9.0): the legacy poll must not eat the reply -------------

// The bench/HIL client loop (evidence/bench-5.0.0/rc-f7553b56/F03): poll every
// 2 s, keep only the LAST poll body, stop when pending=false AND busy=0 (busy=1
// means more may still arrive). All three F03 turns delivered the reply while
// the turn was still wrapping up (busy=1), the consuming slot ate it on that
// interim poll, and the client's final poll read {"reply":"","pending":false,
// "busy":0} - the reply was lost with no way back. The reply must survive every
// poll that is not the client's final one.
static void test_legacy_reply_survives_a_poll_in_the_busy_window() {
  WebChatBook b(41);
  WebSink sink(b);
  const std::string t1 = post(b, "how much protein is left today?");
  TEST_ASSERT_EQUAL(1, b.begin("how much protein is left today?"));
  sink.busy = 1;   // the turn tail: the reply is delivered, the turn has not ended
  sink.send("At most 155 g of protein is left today.");
  // The client's interim poll (busy=1): it reads the reply, and for the client
  // this poll is NOT final - the slot must not retire the reply on it.
  JsonDocument mid = sink.legacyPoll();
  TEST_ASSERT_EQUAL_STRING("At most 155 g of protein is left today.",
                           mid["reply"].as<std::string>().c_str());
  b.end();
  sink.busy = 0;   // the turn is over: the client's final poll (pending false, busy 0)
  JsonDocument fin = sink.legacyPoll();
  TEST_ASSERT_EQUAL_STRING_MESSAGE(
      "At most 155 g of protein is left today.", fin["reply"].as<std::string>().c_str(),
      "the client's final poll lost the reply to its own busy-window poll (bench F03)");
  TEST_ASSERT_FALSE(fin["pending"].as<bool>());
}

// The drain contract must survive the fix: an IDLE poll still consumes, so a
// drain that polls after the turn (tests/hil/run_scenarios.py _drain_reply)
// reads each delivery exactly once - never a replay of the same reply.
static void test_idle_poll_still_consumes_for_a_drain() {
  WebChatBook b(42);
  WebSink sink(b);
  const std::string t1 = post(b, "log a cup of tea, 2 kcal");
  TEST_ASSERT_EQUAL(1, b.begin("log a cup of tea, 2 kcal"));
  sink.send("Logged: cup of tea, 2 kcal.");
  b.end();
  sink.busy = 0;   // the turn is over: every poll now is a drain's final read
  JsonDocument first = sink.legacyPoll();
  TEST_ASSERT_EQUAL_STRING("Logged: cup of tea, 2 kcal.",
                           first["reply"].as<std::string>().c_str());
  JsonDocument second = sink.legacyPoll();
  TEST_ASSERT_EQUAL_STRING_MESSAGE(
      "", second["reply"].as<std::string>().c_str(),
      "an idle poll must still consume: a drain would read the same reply forever");
}

// ---- the route bodies -------------------------------------------------------

static void test_post_body_returns_the_turn_id() {
  JsonDocument d = parse(agent::chatPostJson("w0000002a"));
  TEST_ASSERT_TRUE(d["ok"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("w0000002a", d["turn"].as<std::string>().c_str());
}

// Ruling 202 (v5.2.1): a refused message says why. The turn task up: a reply is being finished (the old line, byte
// for byte). Not up yet in a boot that has not begun it nor been declared degraded: starting up. Otherwise (a
// degraded boot, a task that failed to start or was ended) sending again never helps: not running, restart.
static void test_a_refused_post_says_why_in_each_of_the_three_states() {
  using R = agent::ChatRefusal;
  TEST_ASSERT_EQUAL_STRING("{\"error\":\"Finishing another reply. Send that again in a moment.\"}",
                           agent::chatRefusedJson(R::Busy).c_str());
  TEST_ASSERT_EQUAL_STRING(
      "{\"error\":\"The assistant is still starting up. Send that again in a moment.\"}",
      agent::chatRefusedJson(R::Starting).c_str());
  TEST_ASSERT_EQUAL_STRING(
      "{\"error\":\"The assistant isn't running. Restart the device (unplug it and plug it back in), then send your message again. (ref E02)\"}",
      agent::chatRefusedJson(R::NotRunning).c_str());
  for (R r : {R::Busy, R::Starting, R::NotRunning}) {   // the same {"error": "..."} shape the page reads
    JsonDocument d = parse(agent::chatRefusedJson(r));
    TEST_ASSERT_TRUE(d["error"].is<const char*>());
  }
  // The cases (task up, its start concluded this boot, boot degraded):
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, false, false) == R::Starting);     // before begin()
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, false, false) == R::Starting);     // begin() entered, not concluded
  TEST_ASSERT_TRUE(agent::chatRefusalState(true, true, false) == R::Busy);           // the task is up
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, false, true) == R::NotRunning);    // a degraded boot
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, true, false) == R::NotRunning);    // concluded, the task ended
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, true, false) == R::NotRunning);    // concluded, never created
  // The route asks the device's state through its hook, and holds no literal of its own; main.cpp feeds the hook
  // the three facts it already keeps.
  std::ifstream f("src/net/webui.cpp");
  const std::string web((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  TEST_ASSERT_TRUE(web.find("agent::chatRefusedJson(s_wc.chatRefusal ? s_wc.chatRefusal()") != std::string::npos);
  TEST_ASSERT_TRUE(web.find("finishing a reply; send that again") == std::string::npos);
  // Lane E2-MB1 (the v5.2.1 merge): both engines take a web message onto tg_poll's inbound queue (telegram::begin()
  // makes both, in the shared orchestratorBegin()), so the refusal is one path for both builds: no engine branch
  // between the send and its refusal (lane E2-FIX5's engine-2 form, from the queue alone, gave way to these three).
  const size_t send = web.find("const String turn = s_wc.chatSend(text, files);");
  const size_t refusedAt = web.find("agent::chatRefusedJson(", send);
  TEST_ASSERT_TRUE(send != std::string::npos && refusedAt != std::string::npos);
  TEST_ASSERT_TRUE(web.substr(send, refusedAt - send).find("#if") == std::string::npos);
  std::ifstream m("src/main.cpp");
  const std::string mainSrc((std::istreambuf_iterator<char>(m)), std::istreambuf_iterator<char>());
  TEST_ASSERT_TRUE(mainSrc.find("agent::chatRefusalState(agent::telegram::taskAlive(), "
                                "agent::telegram::startConcluded(),") != std::string::npos);
  // The flag means "the start has concluded": set after the task creation returned, on both outcomes, never at
  // begin()'s entry (a normal boot would read "not running" in between).
  std::ifstream t("src/agent/telegram.cpp");
  const std::string tg((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
  const size_t create = tg.find("xTaskCreatePinnedToCore(pollTask");
  const size_t first = tg.find("g_startConcluded = true;");
  TEST_ASSERT_TRUE(create != std::string::npos && first != std::string::npos && first > create);
  TEST_ASSERT_TRUE(tg.find("g_startConcluded = true;", first + 1) != std::string::npos);   // the other outcome
}

// Lane E2-D1 (the E2-MB1 merge check): a message for a turn task that is gone for good (its start concluded and it is
// not alive: the creation failed, or a failed factory erase ended it while its queue lives on) is refused at once with
// "not running", never booked and queued into a queue nothing drains (the first eight got 200 and no answer). While
// the start has not concluded the queue is still drained once the task comes, so it is taken; a degraded boot has no
// queue (refused at the inject as before).
static void test_a_message_for_a_task_gone_for_good_is_refused_before_booking() {
  TEST_ASSERT_TRUE(agent::chatGoneForGood(/*taskUp=*/false, /*startConcluded=*/true));    // failed or ended
  TEST_ASSERT_FALSE(agent::chatGoneForGood(false, false));                                 // still starting
  TEST_ASSERT_FALSE(agent::chatGoneForGood(true, true));                                   // up: book and queue
  TEST_ASSERT_TRUE(agent::chatRefusalState(false, true, false) == agent::ChatRefusal::NotRunning);   // its line
  // main.cpp's chatSend asks it before it books the turn.
  std::ifstream m("src/main.cpp");
  const std::string src((std::istreambuf_iterator<char>(m)), std::istreambuf_iterator<char>());
  const size_t send = src.find("wc.chatSend = [](const String& t, const String& files) -> String {");
  const size_t ask = src.find("agent::chatGoneForGood(agent::telegram::taskAlive(), agent::telegram::startConcluded())", send);
  const size_t book = src.find("g_webChat.open(", send);
  TEST_ASSERT_TRUE(send != std::string::npos && ask != std::string::npos && book != std::string::npos);
  TEST_ASSERT_TRUE(ask < book);
}

// Lane E2-IN1: a message with files is a turn of its own, its text the batch's own render over the files' labels. It
// claims its one booking whatever it brought and however long its words are, and never one that brought none.
static void test_a_message_with_files_claims_its_own_booking() {
  for (size_t files : {1u, 2u, 10u})
    for (const std::string& words : {std::string(), std::string("what is this?"), std::string("Message 1 of 3 is mine"), std::string(20000, 'w')}) {
      nimbus::orch::MessageBatcher b;
      for (size_t k = 0; k < files; ++k) b.addMedia("web", "web", "", (int)k);
      b.setMediaCaption(0, 0, words);
      for (size_t k = 0; k < files; ++k) {
        nimbus::orch::MediaLabel l;
        l.kind = k ? nimbus::orch::MediaKind::File : nimbus::orch::MediaKind::Image;
        l.k = (int)k + 1;
        l.n = (int)files;
        l.cls = nimbus::orch::MediaClass::Stored;
        l.detail = "chat/f.csv";
        b.setMediaText(0, k, nimbus::orch::mediaSegment(l));
      }
      TEST_ASSERT_EQUAL_size_t(files, b.mediaCountAt(0));   // a long caption pushes none out
      const std::string turn(b.render(0).c_str());
      WebChatBook book;
      const std::string plain = book.open("hello", 1000), id = book.open(words, 1000, true), next = book.open("bye", 1000);
      TEST_ASSERT_EQUAL_INT(1, book.begin("hello"));
      book.deliver("hi");
      book.end();
      TEST_ASSERT_EQUAL_INT(1, book.begin(turn));
      book.deliver("a report");
      book.end();
      TEST_ASSERT_EQUAL_STRING("a report", book.view(id, 1500).reply.c_str());
      TEST_ASSERT_EQUAL_STRING("hi", book.view(plain, 1500).reply.c_str());
      TEST_ASSERT_TRUE(book.view(next, 1500).state == State::Queued);
    }
  WebChatBook book;   // words alone never claim it
  (void)book.open("what is this?", 1000, true);
  TEST_ASSERT_EQUAL_INT(0, book.begin("what is this?"));
}

// Lane E2-IN1 (incoming M1): a text over one queue slot reaches the turn whole, or is refused with 413; never cut.
static void test_a_long_message_is_whole_or_refused() {
  std::ifstream w("src/net/webui.cpp"), t("src/agent/telegram.cpp");
  const std::string web((std::istreambuf_iterator<char>(w)), std::istreambuf_iterator<char>());
  const std::string tg((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
  const size_t cap = web.find("if (text.length() > nimbus::orch::kWebChatTextMax)"), send = web.find("s_wc.chatSend(text, files)");
  TEST_ASSERT_TRUE(cap != std::string::npos && cap < send && web.substr(cap, send - cap).find("413") != std::string::npos);
  TEST_ASSERT_TRUE(tg.find("im.whole = text.length() >= sizeof(im.text) ? psramText(text) : nullptr;") != std::string::npos);
  TEST_ASSERT_TRUE(tg.find("const char* words = im.whole ? im.whole : im.text;") != std::string::npos);
}

// Class guard over every turn state: exactly one of pending / done / gone, and a
// reply only when answered.
static void test_turn_body_flags_are_exclusive_for_every_state() {
  for (State st : {State::Unknown, State::Queued, State::Running, State::Answered}) {
    agent::ChatGetRequest rq;
    rq.hasTurn = true;
    rq.turn = "w1";
    agent::ChatGetDeps deps;
    deps.view = [st](const std::string&) {
      WebChatBook::View v;
      v.state = st;
      if (st == State::Answered) v.reply = "answer";
      return v;
    };
    JsonDocument d = parse(agent::chatGetJson(rq, deps));
    const int flags = (int)d["pending"].as<bool>() + (int)d["done"].as<bool>() +
                      (int)d["gone"].as<bool>();
    TEST_ASSERT_EQUAL_MESSAGE(1, flags, "exactly one of pending/done/gone");
    TEST_ASSERT_EQUAL_STRING("w1", d["turn"].as<std::string>().c_str());
    TEST_ASSERT_EQUAL_STRING(st == State::Answered ? "answer" : "",
                             d["reply"].as<std::string>().c_str());
  }
}

// No turn id = the legacy single slot (consumed); ?watch=1 = activity only and
// it NEVER consumes the slot; a turn id never touches the slot either.
static void test_legacy_watch_and_turn_paths() {
  int polls = 0;
  agent::ChatGetDeps deps;
  deps.legacyPoll = [&polls] { polls++; return std::string("slot reply"); };
  deps.legacyPending = [] { return false; };
  deps.view = [](const std::string&) { return WebChatBook::View(); };
  deps.activity = [](uint32_t& a, int& busy) { a = 5; busy = 2; };

  agent::ChatGetRequest legacy;
  JsonDocument l = parse(agent::chatGetJson(legacy, deps));
  TEST_ASSERT_EQUAL_STRING("slot reply", l["reply"].as<std::string>().c_str());
  TEST_ASSERT_FALSE(l["pending"].as<bool>());
  TEST_ASSERT_EQUAL(1, polls);

  agent::ChatGetRequest watch;
  watch.watch = true;
  JsonDocument w = parse(agent::chatGetJson(watch, deps));
  TEST_ASSERT_EQUAL(1, polls);   // not consumed
  TEST_ASSERT_TRUE(w["reply"].isNull());
  TEST_ASSERT_EQUAL(5, w["async"].as<int>());
  TEST_ASSERT_EQUAL(2, w["busy"].as<int>());

  agent::ChatGetRequest turn;
  turn.hasTurn = true;
  turn.turn = "w9";
  parse(agent::chatGetJson(turn, deps));
  TEST_ASSERT_EQUAL(1, polls);

  // Legacy pending keeps the old inference when no pending hook is wired.
  agent::ChatGetDeps bare;
  JsonDocument p = parse(agent::chatGetJson(legacy, bare));
  TEST_ASSERT_TRUE(p["pending"].as<bool>());
  TEST_ASSERT_TRUE(p["async"].isNull());   // no activity wired -> no activity fields
  agent::ChatGetRequest bareWatch;
  bareWatch.watch = true;
  TEST_ASSERT_EQUAL_STRING("{}", agent::chatGetJson(bareWatch, bare).c_str());
}

// Lane E2-LAT2: the reply is handed to the waiting page when it is whole, not when its turn is over (2.4 s later on a
// board): the POST's poll answers with it at once, what the same turn still delivers (the reply check's line) is
// announced once the turn ended, when its row is in the history, and a turn whose reply never came still ends.
static void test_a_reply_is_there_before_its_turn_ends() {
  WebChatBook b(7);
  const std::string one = post(b, "save milk"), two = post(b, "and eggs");
  TEST_ASSERT_EQUAL(1, b.begin("save milk"));
  b.answered();   // nothing delivered yet: nothing to hand over
  TEST_ASSERT_TRUE(getTurn(b, one)["pending"].as<bool>());
  b.deliver("Saved.");
  TEST_ASSERT_TRUE(getTurn(b, one)["pending"].as<bool>());
  b.answered();
  JsonDocument d = getTurn(b, one);
  TEST_ASSERT_TRUE(d["done"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("Saved.", d["reply"]);
  TEST_ASSERT_TRUE(getTurn(b, two)["pending"].as<bool>());
  const uint32_t async = b.asyncSeq();
  b.deliver("Heads-up: nothing was saved this turn.");
  b.answered();   // the turn's last delivery says so again: the reply stays as it was handed over
  TEST_ASSERT_EQUAL_STRING("Saved.", getTurn(b, one)["reply"]);
  TEST_ASSERT_EQUAL_UINT32(async, b.asyncSeq());   // its row may not be written yet
  b.end();
  TEST_ASSERT_EQUAL_UINT32(async + 1, b.asyncSeq());   // once: the page reads the history again
  TEST_ASSERT_EQUAL_STRING("Saved.", getTurn(b, one)["reply"]);
  // The next turn starts clean, and one with no reply ends its page's wait at its end.
  TEST_ASSERT_EQUAL(1, b.begin("and eggs"));
  b.answered();
  TEST_ASSERT_TRUE(getTurn(b, two)["pending"].as<bool>());
  b.end();
  TEST_ASSERT_TRUE(getTurn(b, two)["done"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", getTurn(b, two)["reply"]);
  TEST_ASSERT_EQUAL_UINT32(async + 1, b.asyncSeq());
  // Outside a booked turn (a routine, a kept message) it does nothing.
  b.answered();
  TEST_ASSERT_EQUAL_UINT32(async + 1, b.asyncSeq());
}

// Lane E2-LAT2: a spoken question's reply is on the panel before its check runs. What the check finds joins the reply;
// the next question starts clean; an agent's report or a notice outside a voice turn takes the panel, as before, and
// so does each one after it.
static void test_the_panel_joins_a_voice_turns_messages_and_nothing_else() {
  agent::VoicePanel p;
  p.turn(true);
  TEST_ASSERT_EQUAL_STRING("Lights off.", p.show("Lights off.").c_str());
  TEST_ASSERT_EQUAL_STRING("Lights off.\n\nThe lights did not change.", p.show("The lights did not change.").c_str());
  p.turn(false);
  TEST_ASSERT_EQUAL_STRING("The report is ready.", p.show("The report is ready.").c_str());
  TEST_ASSERT_EQUAL_STRING("A second report.", p.show("A second report.").c_str());
  p.turn(false);   // a message of another chat ran
  TEST_ASSERT_EQUAL_STRING("A third.", p.show("A third.").c_str());
  p.turn(true);
  TEST_ASSERT_EQUAL_STRING("Ten past nine.", p.show("Ten past nine.").c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_delivery_between_two_turns_is_not_the_second_turns_reply);
  RUN_TEST(test_a_refused_post_says_why_in_each_of_the_three_states);
  RUN_TEST(test_a_message_for_a_task_gone_for_good_is_refused_before_booking);
  RUN_TEST(test_failover_notice_rides_its_own_turn);
  RUN_TEST(test_a_reply_is_there_before_its_turn_ends);
  RUN_TEST(test_spawn_acks_after_the_turn_are_async);
  RUN_TEST(test_spawn_only_turn_is_done_with_no_reply);
  RUN_TEST(test_batched_posts_share_one_turn);
  RUN_TEST(test_capped_single_message_is_claimed);
  RUN_TEST(test_identical_texts_pair_in_order);
  RUN_TEST(test_short_message_never_matches_as_a_prefix);
  RUN_TEST(test_message_that_looks_like_a_batch_header_is_claimed);
  RUN_TEST(test_message_with_an_embedded_nul_is_claimed);
  RUN_TEST(test_unbooked_turn_is_async_and_touches_nothing);
  RUN_TEST(test_lost_booking_is_answered_empty);
  RUN_TEST(test_long_messages_with_a_shared_prefix_pair_in_order);
  RUN_TEST(test_long_message_matches_by_prefix);
  RUN_TEST(test_unknown_and_expired_turns_are_gone);
  RUN_TEST(test_book_is_bounded_and_refuses_only_when_all_live);
  RUN_TEST(test_cancel_forgets_a_booking);
  RUN_TEST(test_turn_ids_unique_and_seeded);
  RUN_TEST(test_post_body_returns_the_turn_id);
  RUN_TEST(test_turn_body_flags_are_exclusive_for_every_state);
  RUN_TEST(test_a_message_with_files_claims_its_own_booking);
  RUN_TEST(test_a_long_message_is_whole_or_refused);
  RUN_TEST(test_legacy_watch_and_turn_paths);
  RUN_TEST(test_routine_reply_is_async_captured_and_never_a_turns_reply);
  RUN_TEST(test_web_delivery_routing_over_every_case);
  RUN_TEST(test_the_panel_joins_a_voice_turns_messages_and_nothing_else);
  RUN_TEST(test_legacy_reply_survives_a_poll_in_the_busy_window);
  RUN_TEST(test_idle_poll_still_consumes_for_a_drain);
  UNITY_END();
  return 0;
}
