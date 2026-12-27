// test_cache_tips - the daily check's cache lifetime suggestion (lane E2-DRM1, v6.1.0 item D1). Layer L1, free.
//
// Every case runs the product: nimbus/orch/cache_tips.h over records made by its own recorder (makeRec) from the
// facts the engine reports, priced by orch::priceFor (the one price lookup). The provider is simulated as the marks
// make it behave (plain_plan.cpp messageMarks): a person's or a routine's request reads the chat's prefix while the
// cache lives (5 minutes from the last request; under 1 hour, the prefix up to the previous turn's stable mark lives
// an hour). The class rules:
//   - the gap is the same chat's and the same head model's, measured from the chat's previous REQUEST of any kind
//     (a routine fire in the chat warms it), and only a person's message with a clean first request counts;
//   - gaps within the engine's warm margin cost the same under both lifetimes, gaps of 5 to 60 minutes cost less at
//     1 hour, longer gaps cost more at 1 hour, at every gap around both edges;
//   - enough data is 30 counted turns spanning 2 days over 3 local days; the month is extrapolated by that span;
//   - a suggestion saves at least 1.00 USD a month AND 10.0 percent, is never the setting in force;
//   - the money saturates: no figure wraps;
//   - the state survives a restart (its JSON), a missing or torn file is the fresh state, the cool-off holds 30 days
//     after a suggestion or the owner's own change, a refused send uses nothing up, the switch off sends nothing;
//   - the check runs only in daytime, quiet, not in a turn, with the clock set, once a day.
#include <unity.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "nimbus/orch/cache_tips.h"
#include "nimbus/orch/price_lookup.h"

namespace ct = nimbus::orch::cachetips;
namespace orch = nimbus::orch;

namespace {

constexpr uint64_t kNow = 1797811200ull;   // 2026-12-21 00:00 UTC
constexpr uint32_t kOwn = 500;             // a person's new message, tokens
constexpr uint32_t kGrowth = 2000;         // what a turn adds after it (the answer, tool results)

orch::EffRate sonnet() { return orch::priceFor("anthropic", "claude-sonnet-5-5", orch::PriceTiers{}).rate; }

ct::Check checkAt(uint16_t inForce, uint64_t now = kNow) {
  ct::Check c;
  c.now = now;
  c.inForce = inForce;
  c.model = ct::modelTag("anthropic", "claude-sonnet-5-5");
  return c;
}

// The device and the provider: turns go through makeRec exactly as turnFor hands them over, and each first request's
// read is what the provider's cache holds for that chat at that moment.
struct Sim {
  struct Chat {
    uint64_t lastEnd = 0;   // the end of the chat's last request (0: none)
    uint32_t prefix = 30000, stable = 0;
    bool lastHour = false;   // its last request's stable marks were 1 hour (a 1-hour entry exists)
  };
  std::map<std::string, Chat> chats;
  ct::Ring ring;
  uint64_t t = kNow - 13 * 86400;
  std::string model = "claude-sonnet-5-5";

  // A turn of `chat` `gapS` after its last request ended, under the lifetime `hour`; `person`: a person's message.
  void turn(const std::string& chat, uint32_t gapS, bool hour, bool person = true, bool clean = true) {
    Chat& c = chats[chat];
    if (c.lastEnd) t = c.lastEnd + gapS;
    else t += gapS;
    const uint64_t gap = c.lastEnd ? t - c.lastEnd : UINT64_MAX;
    ct::TurnOf o;
    o.firstPrefix = clean ? c.prefix + kOwn : 0;
    o.firstRead = !clean ? 0 : gap <= 300 ? c.prefix : (hour && c.lastHour && gap <= 3600) ? c.stable : 0;
    o.firstHour = hour;
    o.chat = ct::hash32(chat.c_str());
    o.model = ct::modelTag("anthropic", model.c_str());
    o.start = t;
    o.durS = 20;
    o.anthropicWire = o.answered = true;
    o.person = person;
    ct::Rec r;
    TEST_ASSERT_TRUE(ct::makeRec(o, r));
    ring.add(r);
    c.stable = c.prefix;
    c.prefix += kOwn + kGrowth;
    c.lastEnd = t + 20;
    c.lastHour = hour;
  }
  void turns(int n, uint32_t gapS, bool hour, const std::string& chat = "c1") {
    for (int i = 0; i < n; i++) turn(chat, gapS, hour);
  }
};

// n person turns of one chat `gapS` apart under the lifetime `hour`, spread over at least three days.
ct::Finding run(int n, uint32_t gapS, bool hour, uint16_t inForce, const orch::EffRate& price = sonnet()) {
  Sim s;
  const uint32_t perDay = (uint32_t)(n + 2) / 3;
  for (int i = 0; i < n; i++) s.turn("c1", i && i % (int)perDay == 0 ? 86400 : gapS, hour);   // a day apart
  return ct::analyze(s.ring.recs, checkAt(inForce, s.t + 3600), price);
}

}  // namespace

void setUp() {}
void tearDown() {}

// ---- the analysis --------------------------------------------------------------------------------

// Every gap around both edges (the engine's warm margin 270 s, and 3,570 s): warm costs the same under both,
// 5 to 60 minutes is cheaper at 1 hour, longer is dearer at 1 hour.
static void test_every_gap_around_the_edges_prices_each_lifetime_by_its_class() {
  const ct::Finding ref = run(45, 120, false, 5);
  for (uint32_t gap : {1u, 60u, 269u, 270u, 271u, 600u, 1800u, 3569u, 3570u, 3571u, 7200u, 20000u}) {
    const ct::Finding f = run(45, gap, false, 5);
    TEST_ASSERT_EQUAL_MESSAGE(45, f.turns, std::to_string(gap).c_str());
    TEST_ASSERT_EQUAL(f.mid + f.cold <= f.turns, true);
    if (gap <= ct::kWarmS) {
      // Only the three first turns of a day (cold under both) differ between the lifetimes.
      TEST_ASSERT_EQUAL_MESSAGE(42, (f.turns - f.mid - f.cold), std::to_string(gap).c_str());
      TEST_ASSERT_TRUE(f.month60 >= f.month5);
      TEST_ASSERT_TRUE(f.month60 - f.month5 <= ref.month60 - ref.month5 + ref.month5 / 50);
    } else if (gap <= ct::kHourWarmS) {
      TEST_ASSERT_EQUAL_MESSAGE(42, f.mid, std::to_string(gap).c_str());
      TEST_ASSERT_TRUE_MESSAGE(f.month60 < f.month5, std::to_string(gap).c_str());
    } else {
      TEST_ASSERT_TRUE_MESSAGE(f.month60 > f.month5, std::to_string(gap).c_str());
    }
  }
}

// The margins in seconds, as the engine's own cold rule (tx::kColdGapS 270 for a 300 s cache): 270 is warm and 280
// is not; 3,570 is inside the hour and 3,580 is not.
static void test_the_warm_margins_are_the_engines() {
  const ct::Finding w = run(45, 270, false, 5);
  TEST_ASSERT_EQUAL(42, w.turns - w.mid - w.cold);
  TEST_ASSERT_EQUAL(42, run(45, 280, false, 5).mid);
  TEST_ASSERT_EQUAL(42, run(45, 3570, false, 5).mid);
  TEST_ASSERT_EQUAL(45, run(45, 3580, false, 5).cold);
}

// Short, 5-60 minute and long gaps under each setting: the tip is the cheaper lifetime, never the one in force.
static void test_short_mid_and_long_gaps_under_each_setting() {
  struct Case { uint32_t gap; uint16_t inForce; uint16_t tip; };
  // Short gaps at 1 hour: only the first message of each day differs, written at 2x instead of 1.25x: 5 minutes pays.
  const Case cases[] = {{120, 5, 0}, {120, 60, 5}, {1200, 5, 60}, {1200, 60, 0}, {7200, 60, 5}, {7200, 5, 0}};
  for (const Case& c : cases) {
    const ct::Finding f = run(45, c.gap, c.inForce == 60, c.inForce);
    char why[64];
    snprintf(why, sizeof why, "gap %u in force %u", (unsigned)c.gap, (unsigned)c.inForce);
    TEST_ASSERT_TRUE_MESSAGE(f.enough, why);
    TEST_ASSERT_EQUAL_MESSAGE(c.tip, f.tip, why);
  }
}

// The gap is the same chat's: chat B's turns between chat A's never make A's gap short.
static void test_the_gap_is_the_same_chats_never_another_chats() {
  Sim s;
  for (int day = 0; day < 3; day++) {
    s.t = kNow - (uint64_t)(10 - day) * 86400;
    for (auto& kv : s.chats) kv.second.lastEnd = 0;
    s.turn("A", 0, false);
    s.turn("B", 240, false);
    for (int i = 0; i < 14; i++) {   // each chat every 8 minutes; the two chats alternate every 4
      s.turn("A", 480, false);
      s.turn("B", 480, false);
    }
  }
  const ct::Finding f = ct::analyze(s.ring.recs, checkAt(5, s.t + 60), sonnet());
  TEST_ASSERT_EQUAL(90, f.turns);
  TEST_ASSERT_EQUAL(0, (f.turns - f.mid - f.cold));
  TEST_ASSERT_EQUAL(84, f.mid);
  TEST_ASSERT_EQUAL(60, f.tip);
}

// A routine or wake-up fire in the chat (a touch, not counted) warms the cache: the owner's message two minutes after
// it is warm, not cold from his own message an hour and a half before.
static void test_a_routine_fire_in_the_chat_warms_the_next_message() {
  for (bool withFire : {false, true}) {
    Sim s;
    s.turns(45, 1200, false);   // the last at 08:30
    const size_t before = s.ring.recs.size();
    if (withFire) {
      s.turn("c1", 5240, false, /*person=*/false);   // a wake-up routine fires in the chat at 10:00
      s.turn("c1", 120, false);                      // the owner at 10:02
    } else {
      s.turn("c1", 5380, false);                     // the owner at 10:02, nothing between
    }
    const ct::Finding f = ct::analyze(s.ring.recs, checkAt(5, s.t + 3600), sonnet());
    TEST_ASSERT_EQUAL(46, f.turns);   // the fire is never counted
    TEST_ASSERT_EQUAL_MESSAGE(withFire ? 1 : 0, (f.turns - f.mid - f.cold), withFire ? "the fire did not warm it" : "warm with no fire");
    TEST_ASSERT_EQUAL(before + (withFire ? 2 : 1), s.ring.recs.size());
  }
}

// A turn answered by a fall-back after the head refused it (or a stand-in, or every request failed) refreshed nothing:
// it leaves no record, so the next message's gap is from the head's own last answer. 1 hour in force: A at 10:00,
// B at 10:20 answered by the fall-back, C at 10:23 on the head: C is 23 minutes after A, not warm.
static void test_a_turn_another_head_answered_refreshes_nothing() {
  for (bool fallBack : {true, false}) {
    Sim s;
    s.turns(45, 1200, true);
    const uint64_t a = s.chats["c1"].lastEnd;
    ct::TurnOf b;
    b.chat = ct::hash32("c1");
    b.model = ct::modelTag("anthropic", "claude-sonnet-5-5");
    b.start = a + 1180;
    b.durS = 40;
    b.anthropicWire = b.answered = b.person = true;
    b.switched = fallBack;   // fallBack: the head answered 529 and the fall-back answered
    b.firstHour = true;
    ct::Rec r;
    TEST_ASSERT_EQUAL(!fallBack, ct::makeRec(b, r));
    if (!fallBack) s.ring.add(r);
    s.turn("c1", (uint32_t)(a + 1380 - s.chats["c1"].lastEnd), true);   // C at 10:23
    const ct::Rec& c = s.ring.recs.back();
    const ct::Finding f = ct::analyze(s.ring.recs, checkAt(60, c.start + 60), sonnet());
    const ct::Finding g = ct::analyze(std::vector<ct::Rec>(s.ring.recs.begin(), s.ring.recs.end() - 1), checkAt(60, c.start + 60), sonnet());
    TEST_ASSERT_EQUAL_MESSAGE(fallBack ? g.mid + 1 : g.mid, f.mid, fallBack ? "C read as warm after a fall-back" : "a real touch");
  }
}

// Only a person's message with a clean first request counts; every other turn its own head answered is a touch (one
// answered by a stand-in or fall-back, or with every request failed, is no record at all: it refreshed nothing), and
// between two counted turns of a chat only its newest touch is kept (an hourly routine never fills the set).
static void test_only_person_turns_count_and_touches_stay_one_per_gap() {
  ct::TurnOf t;
  t.firstPrefix = 1000;
  t.firstRead = 800;
  t.firstHour = true;
  t.chat = ct::hash32("c1");
  t.model = ct::modelTag("anthropic", "claude-sonnet-5-5");
  t.start = kNow;
  t.durS = 70000;
  t.anthropicWire = t.answered = t.person = true;
  ct::Rec r;
  TEST_ASSERT_TRUE(ct::makeRec(t, r));
  TEST_ASSERT_TRUE(r.counted);
  TEST_ASSERT_EQUAL(1000, r.prefix);
  TEST_ASSERT_EQUAL(800, r.read);
  TEST_ASSERT_TRUE(r.hour);
  TEST_ASSERT_EQUAL(0xFFFF, r.dur);   // saturating
  TEST_ASSERT_EQUAL(ct::hash32("c1"), r.chat);
  TEST_ASSERT_NOT_EQUAL(ct::modelTag("anthropic", "claude-opus-5-5"), r.model);
  struct Case { const char* what; void (*edit)(ct::TurnOf&); bool rec, counted; };
  const Case cases[] = {
      {"a routine, report or resume turn", [](ct::TurnOf& o) { o.person = false; }, true, false},
      {"answered by a stand-in or fall-back head", [](ct::TurnOf& o) { o.switched = true; }, false, false},
      {"a resent first request", [](ct::TurnOf& o) { o.firstPrefix = 0; }, true, false},
      {"another wire", [](ct::TurnOf& o) { o.anthropicWire = false; }, false, false},
      {"no request answered", [](ct::TurnOf& o) { o.answered = false; }, false, false},
      {"the clock not set", [](ct::TurnOf& o) { o.start = 1000; }, false, false},
  };
  for (const Case& c : cases) {
    ct::TurnOf o = t;
    c.edit(o);
    ct::Rec x;
    TEST_ASSERT_EQUAL_MESSAGE(c.rec, ct::makeRec(o, x), c.what);
    if (c.rec) TEST_ASSERT_EQUAL_MESSAGE(c.counted, x.counted, c.what);
  }
  Sim s;
  s.turns(3, 600, false);
  for (int h = 0; h < 200; h++) s.turn("c1", 3600, false, /*person=*/false);
  TEST_ASSERT_EQUAL(4, s.ring.recs.size());
  TEST_ASSERT_FALSE(s.ring.recs.back().counted);
}

// Enough data: 30 counted turns spanning 2 days over 3 local days. One evening 2 days ago, or 30 turns over 2 days,
// is not enough; the monthly figure is extrapolated by the span the turns cover, never by the days to now.
static void test_enough_data_needs_a_span_of_two_days_over_three_local_days() {
  Sim evening;
  evening.t = kNow - 2 * 86400 - 3 * 3600;
  evening.turns(40, 600, false);
  ct::Finding f = ct::analyze(evening.ring.recs, checkAt(5), sonnet());
  TEST_ASSERT_EQUAL(40, f.turns);
  TEST_ASSERT_FALSE(f.enough);
  TEST_ASSERT_EQUAL(0, f.tip);
  // 30 turns from 00:10 one day to 23:50 the next: two local days, a span under two days.
  Sim two;
  two.t = kNow - 5 * 86400 + 600;
  two.turns(15, 1200, false);
  two.t = kNow - 4 * 86400 + 60000;
  two.chats["c1"].lastEnd = 0;
  two.turns(15, 1200, false);
  f = ct::analyze(two.ring.recs, checkAt(5), sonnet());
  TEST_ASSERT_EQUAL(30, f.turns);
  TEST_ASSERT_FALSE(f.enough);
  // Three real days.
  f = run(30, 1200, false, 5);
  TEST_ASSERT_TRUE(f.enough);
  TEST_ASSERT_EQUAL(60, f.tip);
  // The same turns spread over twice the span: half the monthly figure.
  Sim a, b;
  for (int d = 0; d < 3; d++) {
    a.t = kNow - (uint64_t)(12 - d * 2) * 86400;
    b.t = kNow - (uint64_t)(12 - d * 4) * 86400;
    a.chats["c1"].lastEnd = b.chats["c1"].lastEnd = 0;
    a.turns(10, 60, false);
    b.turns(10, 60, false);
  }
  const ct::Finding fa = ct::analyze(a.ring.recs, checkAt(5), sonnet());
  const ct::Finding fb = ct::analyze(b.ring.recs, checkAt(5), sonnet());
  TEST_ASSERT_UINT64_WITHIN(fa.month5 / 50, fa.month5, 2 * fb.month5);
  // Each condition alone: 29 turns over three days; 30 turns over three local days within 26 hours (23:00, a whole
  // day, 01:00); 30 turns on two local days two days apart (none between).
  f = run(29, 1200, false, 5);
  TEST_ASSERT_TRUE(f.turns == 29 && f.days >= 2);
  TEST_ASSERT_FALSE(f.enough);
  Sim close;
  close.t = kNow - 6 * 86400 - 3600;   // 23:00
  close.turns(2, 600, false);
  close.turns(26, 3000, false);
  close.t = kNow - 5 * 86400 + 1800;   // 00:30 two local days after the first
  close.chats["c1"].lastEnd = 0;
  close.turns(2, 600, false);
  f = ct::analyze(close.ring.recs, checkAt(5), sonnet());
  TEST_ASSERT_EQUAL(30, f.turns);
  TEST_ASSERT_FALSE(f.enough);
  Sim apart;
  apart.t = kNow - 8 * 86400 + 3600;
  apart.turns(15, 1200, false);
  apart.t = kNow - 6 * 86400 + 3600;
  apart.chats["c1"].lastEnd = 0;
  apart.turns(15, 1200, false);
  f = ct::analyze(apart.ring.recs, checkAt(5), sonnet());
  TEST_ASSERT_EQUAL(30, f.turns);
  TEST_ASSERT_TRUE(f.days >= 2);
  TEST_ASSERT_FALSE(f.enough);
  // A fresh device: nothing.
  f = ct::analyze({}, checkAt(5), sonnet());
  TEST_ASSERT_FALSE(f.enough);
  TEST_ASSERT_EQUAL(0, f.turns);
}

// Only the last 14 days count; a record from the future (a clock that was wrong) never counts.
static void test_only_the_window_counts() {
  Sim old;
  old.t = kNow - 30 * 86400;
  old.turns(40, 1200, false);
  TEST_ASSERT_EQUAL(0, ct::analyze(old.ring.recs, checkAt(5), sonnet()).turns);
  Sim future;
  future.t = kNow + 86400;
  future.turns(40, 1200, false);
  TEST_ASSERT_EQUAL(0, ct::analyze(future.ring.recs, checkAt(5), sonnet()).turns);
}

// Only the current head model's records count (a head changed inside the window).
static void test_only_the_current_head_models_records_count() {
  Sim s;
  s.model = "claude-opus-5-5";
  s.turns(20, 1200, false);
  s.model = "claude-sonnet-5-5";
  s.turns(25, 1200, false);
  TEST_ASSERT_EQUAL(25, ct::analyze(s.ring.recs, checkAt(5, s.t + 60), sonnet()).turns);
}

// A turn that read almost nothing on a gap warm under the lifetime it ran, with no setting change since the chat's
// previous request, is left out; a 1-hour turn after a tool-heavy turn (it reads only the prefix up to the stable
// mark) and the first turn after a setting change stay in.
static void test_a_prefix_rewritten_for_another_reason_is_left_out_and_real_records_stay() {
  for (bool hour : {false, true}) {
    Sim s;
    s.turns(40, hour ? 1200 : 120, hour);
    s.ring.recs[20].read = 0;                            // a compaction rewrote it
    s.ring.recs[30].read = s.ring.recs[30].prefix / 11;  // almost nothing
    TEST_ASSERT_EQUAL(38, ct::analyze(s.ring.recs, checkAt(hour ? 60 : 5, s.t + 60), sonnet()).turns);
  }
  // Tool-heavy turns under 1 hour: each turn adds far more than half the prefix after the stable mark.
  Sim heavy;
  for (int i = 0; i < 40; i++) {
    heavy.turn("c1", 1200, true);
    heavy.chats["c1"].prefix += 30000;   // tool results
  }
  TEST_ASSERT_EQUAL(40, ct::analyze(heavy.ring.recs, checkAt(60, heavy.t + 60), sonnet()).turns);
  // The setting changed inside the window: 20 turns at 5 minutes, then 20 at 1 hour, all 20 minutes apart. The first
  // 1-hour turn reads nothing (no 1-hour entry existed yet), as on a device: it stays, and both lifetimes are costed
  // from the same gaps and prefixes, so the figures equal those of a window run all at 5 minutes.
  Sim mixed, five;
  mixed.turns(20, 1200, false);
  mixed.turns(20, 1200, true);
  five.turns(40, 1200, false);
  const ct::Finding a = ct::analyze(mixed.ring.recs, checkAt(60, mixed.t + 60), sonnet());
  const ct::Finding b = ct::analyze(five.ring.recs, checkAt(60, five.t + 60), sonnet());
  TEST_ASSERT_EQUAL(40, a.turns);
  TEST_ASSERT_EQUAL_UINT64(b.month5, a.month5);
  TEST_ASSERT_UINT64_WITHIN(b.month60 / 100, b.month60, a.month60);
}

// Both lifetimes write a turn's own new blocks under the moving mark at the 5-minute price: on warm gaps a dearer
// 5-minute write raises the 1-hour figure too (through the moving mark alone), and the 5-minute figure at least as much.
static void test_the_moving_mark_writes_at_the_five_minute_price_under_both() {
  orch::EffRate p = sonnet(), w5 = p;
  w5.cacheW *= 2;
  const ct::Finding a = run(45, 120, false, 5, p), b = run(45, 120, false, 5, w5);
  TEST_ASSERT_TRUE(b.month60 > a.month60);
  TEST_ASSERT_TRUE(b.month5 > a.month5);
  TEST_ASSERT_TRUE(b.month60 - a.month60 <= b.month5 - a.month5);   // 5 minutes also writes the cold turns at it
}

// A head with no cache price says nothing; routed heads price through the same lookup.
static void test_a_head_with_no_cache_price_says_nothing_and_routed_prices_through_the_lookup() {
  TEST_ASSERT_EQUAL(60, run(45, 1200, false, 5).tip);
  for (uint64_t orch::EffRate::*f : {&orch::EffRate::cacheR, &orch::EffRate::cacheW, &orch::EffRate::cacheW1h}) {
    orch::EffRate q = sonnet();
    q.*f = 0;
    TEST_ASSERT_EQUAL(0, run(45, 1200, false, 5, q).tip);
  }
  const orch::EffRate routed = orch::priceFor("cumulo", "anthropic/claude-sonnet-5-5", orch::PriceTiers{}).rate;
  TEST_ASSERT_EQUAL(routed.cacheR && routed.cacheW && routed.cacheW1h ? 60 : 0, run(45, 1200, false, 5, routed).tip);
}

// A price change between days: records keep no price; every day is priced at the price passed (the current one).
static void test_a_price_change_prices_every_day_at_the_current_price() {
  orch::EffRate d = sonnet();
  d.cacheR *= 2, d.cacheW *= 2, d.cacheW1h *= 2;
  const ct::Finding a = run(45, 1200, false, 5), b = run(45, 1200, false, 5, d);
  TEST_ASSERT_UINT64_WITHIN(100, 2 * a.month5, b.month5);
  TEST_ASSERT_UINT64_WITHIN(100, 2 * a.month60, b.month60);
  TEST_ASSERT_EQUAL(a.tip, b.tip);
}

// The thresholds exactly: 0.99 USD a month says nothing, 1.00 USD does; 9.9 percent says nothing, 10.0 percent does.
static void test_the_thresholds_are_a_dollar_and_ten_percent_exactly() {
  ct::Finding f;
  f.enough = true;
  struct Case { uint64_t m5, m60; uint16_t tip; };
  const Case cases[] = {
      {5000000, 4010000, 0},     // 0.99 USD (19.8 percent)
      {5000000, 4000000, 60},    // 1.00 USD
      {20000000, 18020000, 0},   // 1.98 USD, 9.9 percent
      {20000000, 18000000, 60},  // 2.00 USD, 10.0 percent
      {20000000, 18000001, 0},   // 9.99999 percent
  };
  for (const Case& c : cases) {
    f.month5 = c.m5;
    f.month60 = c.m60;
    TEST_ASSERT_EQUAL_MESSAGE(c.tip, ct::tipFor(f, 5, sonnet()), std::to_string(c.m60).c_str());
    std::swap(f.month5, f.month60);   // the same saving the other way round, with 1 hour in force
    TEST_ASSERT_EQUAL_MESSAGE(c.tip ? 5 : 0, ct::tipFor(f, 60, sonnet()), std::to_string(c.m60).c_str());
  }
  f.month5 = 5000000, f.month60 = 1;
  f.enough = false;
  TEST_ASSERT_EQUAL(0, ct::tipFor(f, 5, sonnet()));
}

// Saturating money: the largest prefix at the largest price, and two turns of just over half the range each, never
// wrap into a small figure.
static void test_the_money_saturates_and_never_wraps() {
  orch::EffRate half = sonnet();
  half.cacheW = half.cacheW1h = (1ull << 63) + 8;
  Sim two;
  two.chats["a"].prefix = two.chats["b"].prefix = 1000000 - kOwn;
  two.turn("a", 0, false);
  two.turn("b", 60, false);
  const ct::Finding h = ct::analyze(two.ring.recs, checkAt(5, two.t + 60), half);
  TEST_ASSERT_EQUAL(2, h.turns);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, h.month5);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, h.month60);
  // A warm turn whose read part and own new blocks each cost just over half the range: their sum saturates.
  orch::EffRate both = sonnet();
  both.cacheR = both.cacheW = both.cacheW1h = (1ull << 63) + 8;
  ct::Ring ring;
  for (int k = 0; k < 2; k++) {
    ct::TurnOf o;
    o.chat = ct::hash32("c");
    o.model = ct::modelTag("anthropic", "claude-sonnet-5-5");
    o.start = kNow - 3600 + (uint64_t)k * 80;
    o.durS = 20;
    o.anthropicWire = o.answered = o.person = true;
    o.firstPrefix = k ? 2000000 : 10;
    o.firstRead = k ? 1000000 : 0;
    ct::Rec r;
    TEST_ASSERT_TRUE(ct::makeRec(o, r));
    ring.add(r);
  }
  const ct::Finding w = ct::analyze(ring.recs, checkAt(5), both);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, w.month5);
  orch::EffRate huge = sonnet();
  huge.cacheR = huge.cacheW = huge.cacheW1h = UINT64_MAX / 3;
  const ct::Finding f = run(45, 1200, false, 5, huge);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, f.month5);
  TEST_ASSERT_EQUAL(0, f.tip);   // two saturated figures: no saving can be told
}

// ---- the file ------------------------------------------------------------------------------------

// The set keeps the newest 512; its file round-trips; a short, torn, foreign or earlier-format file is dropped.
static void test_the_record_file_round_trips_and_a_torn_one_is_dropped() {
  Sim s;
  s.turns(300, 1200, true, "a");
  s.turns(300, 1200, false, "b");
  TEST_ASSERT_EQUAL(ct::kRecords, s.ring.recs.size());
  const std::string f = s.ring.file();
  ct::Ring back;
  TEST_ASSERT_TRUE(back.load(f.data(), f.size()));
  TEST_ASSERT_EQUAL(s.ring.recs.size(), back.recs.size());
  for (size_t i = 0; i < back.recs.size(); i++) {
    const ct::Rec &x = s.ring.recs[i], &y = back.recs[i];
    TEST_ASSERT_TRUE(x.start == y.start && x.prefix == y.prefix && x.read == y.read && x.dur == y.dur &&
                     x.chat == y.chat && x.model == y.model && x.hour == y.hour && x.counted == y.counted);
  }
  for (size_t cut : {(size_t)0, (size_t)3, (size_t)4 + 19, f.size() - 1, f.size() + 1}) {
    const std::string t = cut <= f.size() ? f.substr(0, cut) : f + "x";
    TEST_ASSERT_FALSE_MESSAGE(back.load(t.data(), t.size()), std::to_string(cut).c_str());
    TEST_ASSERT_EQUAL(0, back.recs.size());
  }
  std::string earlier = f;
  earlier[3] = '1';   // the NCU1 records of an earlier build of this lane
  TEST_ASSERT_FALSE(back.load(earlier.data(), earlier.size()));
  std::string unset = f;
  for (int i = 0; i < 4; i++) unset[4 + i] = 0;   // the first record's start: the clock not set
  TEST_ASSERT_FALSE(back.load(unset.data(), unset.size()));
  const std::string empty = ct::Ring().file();
  TEST_ASSERT_TRUE(back.load(empty.data(), empty.size()));   // an empty set is a whole file
}

// ---- the state and the day ----------------------------------------------------------------------

static ct::Finding tipOf(uint16_t tip) {
  ct::Finding f;
  f.enough = true;
  f.tip = tip;
  return f;
}

// A suggestion starts 30 days of cool-off, also when the owner said no or ignored it; the state survives a restart
// every day of the 30; after it the same suggestion may go again.
static void test_the_cool_off_holds_thirty_days_across_restarts() {
  const int64_t day0 = 20443;
  ct::TipState st;
  ct::Day d = ct::decide(st, day0, 5, true, tipOf(60));
  TEST_ASSERT_TRUE(d.send && d.save);
  st = ct::parseState(ct::stateText(d.next).c_str());
  TEST_ASSERT_EQUAL(day0, st.cool);
  int sends = 0;
  for (int64_t day = day0; day < day0 + (int64_t)ct::kCoolDays; day++) {
    d = ct::decide(st, day, 5, true, tipOf(60));
    sends += d.send;
    if (d.save) st = ct::parseState(ct::stateText(d.next).c_str());
  }
  TEST_ASSERT_EQUAL(0, sends);
  TEST_ASSERT_TRUE(ct::decide(st, day0 + ct::kCoolDays, 5, true, tipOf(60)).send);
}

// A refused send uses nothing up: the state the device keeps is decide(..., on=false), with no cool-off.
static void test_a_refused_send_uses_nothing_up() {
  const ct::TipState st{0, 5};
  const ct::Day sent = ct::decide(st, 700, 5, true, tipOf(60));
  TEST_ASSERT_TRUE(sent.send);
  const ct::Day refused = ct::decide(st, 700, 5, false, tipOf(60));
  TEST_ASSERT_FALSE(refused.send);
  TEST_ASSERT_EQUAL(0, refused.next.cool);
  TEST_ASSERT_TRUE(ct::decide(refused.next, 701, 5, true, tipOf(60)).send);   // the next day it goes
}

// The owner's own change of the lifetime starts the cool-off too (no suggestion of the reverse the next day).
static void test_the_owners_change_starts_the_cool_off() {
  ct::Day d = ct::decide(ct::TipState(), 100, 5, true, ct::Finding());   // the first check: seen, no cool-off
  TEST_ASSERT_TRUE(d.save);
  TEST_ASSERT_FALSE(d.send);
  TEST_ASSERT_EQUAL(0, d.next.cool);
  d = ct::decide(d.next, 101, 60, true, tipOf(5));   // the owner moved to 1 hour; the data says 5
  TEST_ASSERT_FALSE(d.send);
  TEST_ASSERT_EQUAL(101, d.next.cool);
  TEST_ASSERT_EQUAL(60, d.next.seen);
  TEST_ASSERT_FALSE(ct::decide(d.next, 130, 60, true, tipOf(5)).send);
  TEST_ASSERT_TRUE(ct::decide(d.next, 131, 60, true, tipOf(5)).send);
}

// Never the setting in force; the switch off sends nothing and starts nothing; a clock moved back stays cooling; a
// cool-off dated years ahead starts again today; a missing or unreadable state file is the fresh state.
static void test_never_in_force_never_off_and_the_clock_cases() {
  for (uint16_t inForce : {(uint16_t)5, (uint16_t)60})
    TEST_ASSERT_FALSE(ct::decide(ct::TipState{0, inForce}, 500, inForce, true, tipOf(inForce)).send);
  const ct::Day off = ct::decide(ct::TipState{0, 5}, 500, 5, false, tipOf(60));
  TEST_ASSERT_FALSE(off.send);
  TEST_ASSERT_EQUAL(0, off.next.cool);
  TEST_ASSERT_FALSE(ct::decide(ct::TipState{500, 5}, 480, 5, true, tipOf(60)).send);
  const ct::Day far = ct::decide(ct::TipState{500 + 3650, 5}, 500, 5, true, tipOf(60));
  TEST_ASSERT_FALSE(far.send);
  TEST_ASSERT_TRUE(far.save);
  TEST_ASSERT_EQUAL(500, far.next.cool);
  TEST_ASSERT_TRUE(ct::decide(far.next, 530, 5, true, tipOf(60)).send);
  TEST_ASSERT_FALSE(ct::decide(ct::TipState{0, 5}, 500, 5, true, ct::Finding()).send);   // no data: nothing
  for (const char* bad : {"", "{", "x 5", "20443", "20443 7", "-5 5", "20443 5 extra", "{\"cool\":1,\"seen\":5}"}) {
    const ct::TipState s = ct::parseState(bad);
    TEST_ASSERT_EQUAL_MESSAGE(0, s.cool, bad);
    TEST_ASSERT_EQUAL_MESSAGE(0, s.seen, bad);
  }
  const ct::TipState kept = ct::parseState("20443 60\n");
  TEST_ASSERT_EQUAL(20443, kept.cool);
  TEST_ASSERT_EQUAL(60, kept.seen);
}

// The check runs only with the clock set, in daytime (09:00 to 21:00 local), once a day, never in a turn, and only
// after 10 quiet minutes. Any other minute (a starved day included) runs nothing and so uses nothing up.
static void test_the_check_runs_only_daytime_quiet_and_once_a_day() {
  int runs = 0;
  for (uint16_t minute = 0; minute < 1440; minute++) {
    const bool due = ct::dueNow(kNow, minute, 7, 6, false, ct::kQuietMs);
    TEST_ASSERT_EQUAL_MESSAGE(minute >= 540 && minute < 1260, due, std::to_string(minute).c_str());
    runs += due;
  }
  TEST_ASSERT_EQUAL(720, runs);
  TEST_ASSERT_FALSE(ct::dueNow(kNow, 600, 7, 7, false, ct::kQuietMs));
  TEST_ASSERT_FALSE(ct::dueNow(kNow, 600, 7, 6, true, ct::kQuietMs));
  TEST_ASSERT_FALSE(ct::dueNow(kNow, 600, 7, 6, false, ct::kQuietMs - 1));
  TEST_ASSERT_FALSE(ct::dueNow(1000, 600, 7, 6, false, ct::kQuietMs));
}

// The line: what was seen in numbers, both monthly costs, how to apply it; nothing without a tip.
static void test_the_line_names_the_numbers_and_how_to_apply_it() {
  const ct::Finding f = run(45, 1200, false, 5);
  TEST_ASSERT_EQUAL(60, f.tip);
  const std::string t = ct::tipText(f);
  for (const char* part : {"42 of your 45 messages", "5 to 60 minutes", "(average gap 20 minutes)", "a month at 1 hour, against $",
                           " now.", "Say so and I will change it", "Assistant > Abilities > Tool use"})
    TEST_ASSERT_TRUE_MESSAGE(t.find(part) != std::string::npos, part);
  TEST_ASSERT_TRUE(t.find("\xE2\x80\x94") == std::string::npos);   // no em dash
  TEST_ASSERT_EQUAL_STRING("", ct::tipText(ct::Finding()).c_str());
  const ct::Finding g = run(45, 7200, true, 60);
  TEST_ASSERT_EQUAL(5, g.tip);
  TEST_ASSERT_TRUE(ct::tipText(g).find("more than an hour") != std::string::npos);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_gap_around_the_edges_prices_each_lifetime_by_its_class);
  RUN_TEST(test_the_warm_margins_are_the_engines);
  RUN_TEST(test_short_mid_and_long_gaps_under_each_setting);
  RUN_TEST(test_the_gap_is_the_same_chats_never_another_chats);
  RUN_TEST(test_a_routine_fire_in_the_chat_warms_the_next_message);
  RUN_TEST(test_only_person_turns_count_and_touches_stay_one_per_gap);
  RUN_TEST(test_a_turn_another_head_answered_refreshes_nothing);
  RUN_TEST(test_enough_data_needs_a_span_of_two_days_over_three_local_days);
  RUN_TEST(test_only_the_window_counts);
  RUN_TEST(test_only_the_current_head_models_records_count);
  RUN_TEST(test_a_prefix_rewritten_for_another_reason_is_left_out_and_real_records_stay);
  RUN_TEST(test_the_moving_mark_writes_at_the_five_minute_price_under_both);
  RUN_TEST(test_a_head_with_no_cache_price_says_nothing_and_routed_prices_through_the_lookup);
  RUN_TEST(test_a_price_change_prices_every_day_at_the_current_price);
  RUN_TEST(test_the_thresholds_are_a_dollar_and_ten_percent_exactly);
  RUN_TEST(test_the_money_saturates_and_never_wraps);
  RUN_TEST(test_the_record_file_round_trips_and_a_torn_one_is_dropped);
  RUN_TEST(test_the_cool_off_holds_thirty_days_across_restarts);
  RUN_TEST(test_a_refused_send_uses_nothing_up);
  RUN_TEST(test_the_owners_change_starts_the_cool_off);
  RUN_TEST(test_never_in_force_never_off_and_the_clock_cases);
  RUN_TEST(test_the_check_runs_only_daytime_quiet_and_once_a_day);
  RUN_TEST(test_the_line_names_the_numbers_and_how_to_apply_it);
  return UNITY_END();
}
