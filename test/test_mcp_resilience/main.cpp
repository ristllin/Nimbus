#include <unity.h>

#include <algorithm>
#include <string>
#include <vector>

#include "nimbus/net/tg_poll_sched.h"   // tgPollBesideAgentsS
#include "nimbus/orch/mcp_resilience.h"

using namespace nimbus::orch::mcp;

void setUp() {}
void tearDown() {}

// ---- retryability -----------------------------------------------------------

static void test_retryable_transient() {
  TEST_ASSERT_TRUE(isRetryable(ErrorKind::Timeout, 0));
  TEST_ASSERT_TRUE(isRetryable(ErrorKind::Connect, 0));
  TEST_ASSERT_TRUE(isRetryable(ErrorKind::Empty, 0));
  TEST_ASSERT_TRUE(isRetryable(ErrorKind::Http, 503));
  TEST_ASSERT_TRUE(isRetryable(ErrorKind::Http, 500));
}

static void test_not_retryable_definitive() {
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::Unauthorized, 401));
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::Malformed, 200));
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::Rpc, 200));
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::TooLarge, 200));
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::Http, 400));  // 4xx is the client's fault
  TEST_ASSERT_FALSE(isRetryable(ErrorKind::Http, 404));
}

// ---- backoff ----------------------------------------------------------------

static void test_backoff_grows_and_caps() {
  RetryConfig c;  // base 250, cap 4000
  // jitter 0 -> the low end (window/2)
  TEST_ASSERT_EQUAL_UINT32(125, retryDelayMs(c, 0, 0));   // window 250
  TEST_ASSERT_EQUAL_UINT32(250, retryDelayMs(c, 1, 0));   // window 500
  TEST_ASSERT_EQUAL_UINT32(500, retryDelayMs(c, 2, 0));   // window 1000
  // deep attempts saturate at the cap (window 4000 -> half 2000)
  TEST_ASSERT_EQUAL_UINT32(2000, retryDelayMs(c, 20, 0));
  TEST_ASSERT_EQUAL_UINT32(2000, retryDelayMs(c, 100, 0));  // no overflow blowup
}

static void test_backoff_jitter_within_window() {
  RetryConfig c;
  // attempt 2 -> window 1000, delay in [500, 1000]
  for (uint32_t j = 0; j < 5000; j += 137) {
    uint32_t d = retryDelayMs(c, 2, j);
    TEST_ASSERT_TRUE(d >= 500 && d <= 1000);
  }
}

// ---- circuit breaker --------------------------------------------------------

static void test_breaker_opens_after_threshold() {
  CircuitBreaker b(BreakerConfig{3, 30000});
  TEST_ASSERT_TRUE(b.allow(0));
  b.onFailure(0);
  TEST_ASSERT_EQUAL(1, b.consecutiveFailures());
  TEST_ASSERT_TRUE(b.allow(1));
  b.onFailure(1);
  TEST_ASSERT_TRUE(b.allow(2));
  b.onFailure(2);  // third failure -> Open
  TEST_ASSERT_EQUAL(BreakerState::Open, b.state());
  TEST_ASSERT_FALSE(b.allow(3));  // now fails fast
}

static void test_breaker_success_resets() {
  CircuitBreaker b(BreakerConfig{3, 30000});
  b.onFailure(0);
  b.onFailure(1);
  TEST_ASSERT_EQUAL(2, b.consecutiveFailures());
  b.onSuccess();
  TEST_ASSERT_EQUAL(0, b.consecutiveFailures());
  TEST_ASSERT_EQUAL(BreakerState::Closed, b.state());
}

static void test_breaker_cooldown_then_halfopen_probe_success() {
  CircuitBreaker b(BreakerConfig{2, 1000});
  b.onFailure(100);
  b.onFailure(200);  // -> Open at 200
  TEST_ASSERT_FALSE(b.allow(500));       // still cooling
  TEST_ASSERT_EQUAL_UINT32(700, b.cooldownRemaining(500));  // 1000 - (500-200)
  TEST_ASSERT_TRUE(b.allow(1300));       // cooldown elapsed -> HalfOpen probe
  TEST_ASSERT_EQUAL(BreakerState::HalfOpen, b.state());
  b.onSuccess();                          // probe ok -> Closed
  TEST_ASSERT_EQUAL(BreakerState::Closed, b.state());
  TEST_ASSERT_TRUE(b.allow(1400));
}

static void test_breaker_halfopen_probe_failure_reopens() {
  CircuitBreaker b(BreakerConfig{2, 1000});
  b.onFailure(0);
  b.onFailure(10);  // Open at 10
  TEST_ASSERT_TRUE(b.allow(1100));  // HalfOpen probe
  b.onFailure(1100);                // probe fails -> Open again, cooldown restarts
  TEST_ASSERT_EQUAL(BreakerState::Open, b.state());
  TEST_ASSERT_FALSE(b.allow(1200));
  TEST_ASSERT_TRUE(b.allow(2200));  // cooldown from 1100 elapsed
}

static void test_breaker_default_closed_allows() {
  CircuitBreaker b;
  TEST_ASSERT_TRUE(b.allow(0));
  TEST_ASSERT_EQUAL(BreakerState::Closed, b.state());
  TEST_ASSERT_EQUAL_UINT32(0, b.cooldownRemaining(0));
}

// ---- which server's tool list is read next (lane E2-ASK1, item 233) ----------
// The device's table over the choice: one server a message, `seconds` apart; a dead one fails and its breaker counts, as in connectors.cpp.
struct Table {
  struct Server {
    bool dead = false, read = false;
    uint32_t askedMs = 0;
    int asks = 0;
    CircuitBreaker breaker;
  };
  std::vector<Server> servers;
  uint32_t now = 1000;
  explicit Table(const std::vector<bool>& dead) {
    for (const bool d : dead) add(d);
  }
  void add(bool dead) {
    servers.emplace_back();
    servers.back().dead = dead;
  }
  int message(uint32_t seconds) {
    now += seconds * 1000;
    std::vector<ListAsk> asks;
    for (const Server& s : servers) asks.push_back({!s.read && s.breaker.cooldownRemaining(now) == 0, s.askedMs});
    const int at = nextListToAsk(asks, now);
    if (at < 0) return at;
    Server& s = servers[at];
    TEST_ASSERT_TRUE_MESSAGE(!s.read && s.breaker.allow(now), "asked one that is read, or that its breaker holds back");
    s.askedMs = now;
    ++s.asks;
    if (s.dead) s.breaker.onFailure(now);
    else { s.breaker.onSuccess(); s.read = true; }
    return at;
  }
};

static void test_a_dead_server_does_not_keep_the_next_ones_unread() {
  for (const uint32_t apart : {uint32_t(5), uint32_t(31), uint32_t(600)}) {   // seconds; the breaker's cooldown is 30
    Table t({true, false, false});
    TEST_ASSERT_EQUAL(0, t.message(apart));
    (void)t.message(apart);
    (void)t.message(apart);
    TEST_ASSERT_TRUE_MESSAGE(t.servers[1].read && t.servers[2].read, ("not read, messages " + std::to_string(apart) + " s apart").c_str());
    TEST_ASSERT_EQUAL(0, t.message(apart));   // then the dead one again: it may be back
  }
}

// Whichever of six are dead: a live one is read in as many messages as there are servers, and the dead ones take turns.
static void test_every_server_gets_its_turn_whoever_is_dead() {
  for (int mask = 0; mask < 64; ++mask) {
    std::vector<bool> dead;
    for (int i = 0; i < 6; ++i) dead.push_back(((mask >> i) & 1) != 0);
    Table t(dead);
    for (int m = 0; m < 6; ++m) (void)t.message(31);
    for (const Table::Server& s : t.servers) TEST_ASSERT_EQUAL_MESSAGE(!s.dead, s.read, "a live server is not read after six messages");
    for (int m = 0; m < 25; ++m) (void)t.message(31);
    int least = 1000, most = 0;
    for (const Table::Server& s : t.servers) {
      if (!s.dead) { TEST_ASSERT_EQUAL(1, s.asks); continue; }
      least = std::min(least, s.asks);
      most = std::max(most, s.asks);
    }
    if (mask) TEST_ASSERT_TRUE_MESSAGE(most - least <= 1, "one dead server was asked more often than another");
  }
}

static void test_a_server_added_later_goes_before_those_that_failed() {
  Table t({true, true});
  for (int m = 0; m < 5; ++m) (void)t.message(31);
  t.add(false);
  TEST_ASSERT_EQUAL(2, t.message(31));
  TEST_ASSERT_TRUE(t.servers[2].read);
}

static void test_the_longest_not_asked_goes_first() {
  TEST_ASSERT_EQUAL(-1, nextListToAsk({}, 1000));
  TEST_ASSERT_EQUAL(-1, nextListToAsk({{false, 0}, {false, 10}}, 1000));
  TEST_ASSERT_EQUAL(1, nextListToAsk({{true, 900}, {true, 100}, {true, 500}}, 1000));
  TEST_ASSERT_EQUAL(2, nextListToAsk({{true, 900}, {false, 100}, {true, 0}, {true, 0}}, 1000));   // never asked: the first of them in the list
  TEST_ASSERT_EQUAL(1, nextListToAsk({{true, 50}, {true, 0xFFFFFF00u}}, 1000));   // the clock went past its end between the two
  TEST_ASSERT_EQUAL(1, nextListToAsk({{true, 0xFFFFFF00u}, {true, 0}}, 100));     // and just after that a server is added
}

// After a start: seven servers, of which some do not answer for 8 s. Between messages one list is read every 5 s at most, and the
// wait for Telegram, 30 s long, is no longer one list long (the board round of v6.6.0, step 16: the seventh after 3.5 minutes).
static void test_the_lists_are_read_at_their_own_pace() {
  for (int mask = 0; mask < 128; ++mask) {
    std::vector<ListAsk> servers(7, ListAsk{true, 0});
    ListPace pace;
    uint32_t now = 0xFFFFC000u, last = 0;   // the clock goes past its end meanwhile
    const uint32_t start = now;
    int asked = 0, polls = 0;
    while (pace.msToNext(now) != UINT32_MAX && polls < 1000) {
      if (pace.due(now)) {
        pace.looks(now);
        const int at = nextListToAsk(servers, now);
        pace.found(at >= 0 && servers[at].askedMs == 0);
        if (at >= 0 && servers[at].askedMs == 0) {
          if (asked++) TEST_ASSERT_TRUE_MESSAGE(now - last >= ListPace::kEveryMs, "two lists within 5 s");
          last = now;
          servers[at].askedMs = now | 1;
          if ((mask >> at) & 1) now += 8000;   // it does not answer: it still waits, and holds up no other
          else servers[at].waits = false;
          now += 300;
        }
      }
      now += 1000u * (uint32_t)nimbus::net::tgPollBesideAgentsS(pace.msToNext(now), 30);
      ++polls;
    }
    TEST_ASSERT_EQUAL(7, asked);
    TEST_ASSERT_TRUE_MESSAGE(now - start < 7 * 9400 + 6000 + 31000, std::to_string(now - start).c_str());
    TEST_ASSERT_TRUE(polls <= 9);   // and Telegram is not asked all the time
    TEST_ASSERT_EQUAL(30, nimbus::net::tgPollBesideAgentsS(pace.msToNext(now), 30));   // none is left: the wait is as long as before
  }
  ListPace later;
  later.looks(100), later.found(false);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, later.msToNext(100));
  TEST_ASSERT_TRUE(!later.due(5099) && later.due(5100));   // a server that came new is found as before
  later.looks(5100), later.found(true);
  TEST_ASSERT_EQUAL_UINT32(5000, later.msToNext(5100));
}

// A call to a tool of a server whose list is not read asks it in the call, not again and again while it is away.
static void test_when_a_call_asks_for_the_list() {
  for (const bool pressed : {false, true}) {
    TEST_ASSERT_TRUE(listAskedInCall({true, 0}, 5, pressed));
    TEST_ASSERT_FALSE(listAskedInCall({false, 0}, 5, pressed));   // read, or resting after three failures
    TEST_ASSERT_EQUAL(pressed, listAskedInCall({true, 1001}, 31000, pressed));
    TEST_ASSERT_TRUE(listAskedInCall({true, 1001}, 31001, pressed));
    TEST_ASSERT_EQUAL(pressed, listAskedInCall({true, 0xFFFFFF01u}, 1000, pressed));
    for (const uint32_t at : {1u, 1000u, 1001u, 0xFFFFFFFEu, 0xFFFFFFFFu}) {   // asked again in the very millisecond it was marked
      TEST_ASSERT_EQUAL(pressed, listAskedInCall({true, askedAt(at)}, at, pressed));
      TEST_ASSERT_TRUE(listAskedInCall({true, askedAt(at)}, at + 30000u, pressed));
    }
    TEST_ASSERT_TRUE(askedAt(0) != 0);
  }
}

// Which server a call names, in both spellings: a name may fit two of them.
static void test_whose_tool_a_name_is() {
  const struct {
    const char *slug, *name;
    bool its;
  } cases[] = {{"mail", "mcp.mail.send", true},      {"mail", "mcp_mail_send", true},       {"mail", "mcp_mail_work_send", true},
               {"mail_work", "mcp_mail_work_send", true}, {"mail_work", "mcp.mail_work.send", true}, {"mail", "mcp.mail_work.send", false},
               {"mail", "mcp.mailbox.send", false},  {"mail", "mcp.mail", false},           {"mail", "mcp.mail.", false},
               {"mail", "mail.send", false},         {"mail", "mcpxmail.send", false},      {"", "mcp..send", false},
               {"bench_cal", "mcp.bench-cal.change", false}};
  for (const auto& c : cases) TEST_ASSERT_EQUAL_MESSAGE(c.its, namesToolOf(c.slug, c.name), c.name);
  for (const char* n : {"mcp.a", "mcp_a_b"}) TEST_ASSERT_TRUE_MESSAGE(spelledNamespaced(n), n);
  for (const char* n : {"", "mcp", "mcp.", "mcp-a", "web_search", "mc.p"}) TEST_ASSERT_FALSE_MESSAGE(spelledNamespaced(n), n);
}

// Lane E2-ASK2: which answers say that nothing was begun, and which of them a new session cures.
void test_what_a_server_did_not_begin() {
  for (int status = 0; status < 600; ++status) {
    const bool door = status == 401 || status == 403 || status == 404 || status == 429;
    TEST_ASSERT_EQUAL_MESSAGE(door, refusedUnread(status), std::to_string(status).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(status == 404 || status == 400, sessionGone(status, true), std::to_string(status).c_str());
    TEST_ASSERT_FALSE_MESSAGE(sessionGone(status, false), std::to_string(status).c_str());   // no session: nothing to open anew
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_retryable_transient);
  RUN_TEST(test_not_retryable_definitive);
  RUN_TEST(test_backoff_grows_and_caps);
  RUN_TEST(test_backoff_jitter_within_window);
  RUN_TEST(test_breaker_opens_after_threshold);
  RUN_TEST(test_breaker_success_resets);
  RUN_TEST(test_breaker_cooldown_then_halfopen_probe_success);
  RUN_TEST(test_breaker_halfopen_probe_failure_reopens);
  RUN_TEST(test_breaker_default_closed_allows);
  RUN_TEST(test_a_dead_server_does_not_keep_the_next_ones_unread);
  RUN_TEST(test_every_server_gets_its_turn_whoever_is_dead);
  RUN_TEST(test_a_server_added_later_goes_before_those_that_failed);
  RUN_TEST(test_the_longest_not_asked_goes_first);
  RUN_TEST(test_the_lists_are_read_at_their_own_pace);
  RUN_TEST(test_when_a_call_asks_for_the_list);
  RUN_TEST(test_whose_tool_a_name_is);
  RUN_TEST(test_what_a_server_did_not_begin);
  return UNITY_END();
}
