#pragma once
// Lane E2-DRM1: the turn's first request, as the daily check's record reads it (TurnOutcome::first; RAM only). Set only for a first request that went out once and clean on a person chat's
// stable marks; a resend, another chat kind or a fail-over leaves it 0, so the check leaves that turn out.
#include <unity.h>

#include <string>

#include "../support/tx_battery/fixtures.h"
#include "engine_tests.h"
#include "nimbus/harness/plain/route.h"

namespace drm1_tests {

namespace plain = agent::plain;
namespace sp = harness_test::scripted;

inline sp::Step withCache(sp::Step s, uint32_t read, uint32_t write) {
  s.usage.cacheRead = read;
  s.usage.cacheWrite = write;
  return s;
}

// A clean first request: its read plus write, its read, and the lifetime the turn's marks asked for; a tool turn's
// later requests never move it.
inline void test_drm1_the_first_clean_request_is_the_turns_prefix() {
  for (bool hour : {false, true}) {
    txb::Battery b;
    b.stablePrefix = true;
    b.longCache = hour;
    b.world.files["notes/a.md"] = "alpha";
    b.model.push(withCache(sp::call("read_file", R"({"path":"notes/a.md"})"), 30000, 1200));
    b.model.push(withCache(sp::say("It says alpha."), 31000, 300));
    plain::TurnOutcome out;
    TXB_OK(b.owner("what does a say", out));
    TEST_ASSERT_EQUAL_UINT32(31200, out.first.prefix);
    TEST_ASSERT_EQUAL_UINT32(30000, out.first.read);
    TEST_ASSERT_EQUAL(hour, out.first.hour);
  }
}

// No stable marks (a routine's own engine, a rig): no prefix to compare.
inline void test_drm1_no_stable_marks_no_prefix() {
  txb::Battery b;
  b.model.push(withCache(sp::say("Hello."), 30000, 1200));
  plain::TurnOutcome out;
  TXB_OK(b.owner("hi", out));
  TEST_ASSERT_EQUAL_UINT32(0, out.first.prefix);
}

// A first request sent again (refused, then answered): its usage is not the gap's, so no prefix.
inline void test_drm1_a_resent_first_request_is_no_prefix() {
  txb::Battery b;
  b.stablePrefix = true;
  b.longCache = true;   // the lifetime in force rides the record of an unclean turn too
  b.model.push(sp::httpError(429));
  b.model.push(withCache(sp::say("Hello."), 30000, 1200));
  plain::TurnOutcome out;
  TXB_OK(b.owner("hi", out));
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_EQUAL_UINT32(0, out.first.prefix);
  TEST_ASSERT_TRUE(out.first.hour);
  // The next turn's clean first request is its own again.
  b.model.push(withCache(sp::say("Again."), 31000, 100));
  plain::TurnOutcome next;
  TXB_OK(b.owner("again", next));
  TEST_ASSERT_EQUAL_UINT32(31100, next.first.prefix);
}

// The predicate itself, every guard: a clean first exchange is clean; each one of the guards alone makes it not; the
// dropped bits that change only parameters (effort, schema, forced choice, the clamped cap, tool choice none,
// reasoning) keep it clean, the ones that change the cached prefix (photos, a file reference) do not.
inline void test_drm1_every_guard_of_a_clean_first_request() {
  plain::ExchangeResult ok;
  ok.requests = 1;
  TEST_ASSERT_TRUE(plain::cleanFirstRequest(ok, 0, 0, true));
  TEST_ASSERT_FALSE_MESSAGE(plain::cleanFirstRequest(ok, 1, 0, true), "a head request before it");
  TEST_ASSERT_FALSE_MESSAGE(plain::cleanFirstRequest(ok, 0, 1, true), "a switched head");
  TEST_ASSERT_FALSE_MESSAGE(plain::cleanFirstRequest(ok, 0, 0, false), "no stable marks");
  struct Case { const char* what; void (*edit)(plain::ExchangeResult&); };
  const Case bad[] = {
      {"sent twice", [](plain::ExchangeResult& x) { x.requests = 2; }},
      {"not sent", [](plain::ExchangeResult& x) { x.requests = 0; }},
      {"a ladder rung", [](plain::ExchangeResult& x) { x.climbs = 1; }},
      {"photos left out", [](plain::ExchangeResult& x) { x.dropped = plain::dropped::kPhotos; }},
      {"a file reference left out", [](plain::ExchangeResult& x) { x.dropped = plain::dropped::kFileRef; }},
      {"a fail-over", [](plain::ExchangeResult& x) { x.failOver = true; }},
      {"an error", [](plain::ExchangeResult& x) { x.err = plain::ExchangeErr::RateLimited; }},
  };
  for (const Case& c : bad) {
    plain::ExchangeResult x = ok;
    c.edit(x);
    TEST_ASSERT_FALSE_MESSAGE(plain::cleanFirstRequest(x, 0, 0, true), c.what);
  }
  for (uint16_t bit : {plain::dropped::kEffort, plain::dropped::kSchema, plain::dropped::kForcedChoice,
                       plain::dropped::kCapClamped, plain::dropped::kChoiceNone, plain::dropped::kReasoning}) {
    plain::ExchangeResult x = ok;
    x.dropped = bit;
    TEST_ASSERT_TRUE_MESSAGE(plain::cleanFirstRequest(x, 0, 0, true), std::to_string(bit).c_str());
  }
}

inline void run() {
  RUN_TEST(test_drm1_every_guard_of_a_clean_first_request);
  RUN_TEST(test_drm1_the_first_clean_request_is_the_turns_prefix);
  RUN_TEST(test_drm1_no_stable_marks_no_prefix);
  RUN_TEST(test_drm1_a_resent_first_request_is_no_prefix);
}

}  // namespace drm1_tests
