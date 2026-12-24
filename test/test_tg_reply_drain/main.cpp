// test_tg_reply_drain - the reply queue's send rules (nimbus/net/tg_reply_drain.h), with a
// fake Telegram: a scripted answer per POST and the chat as Telegram would hold it.
//
// The class under test: whatever Telegram answers and however producers fill the queue,
// a part reaches the chat at most kTgUnconfirmedCopies times, the parts reach it in queue
// order, a part is only ever dropped after kTgSendTries attempts Telegram refused or could
// not take (or after kTgUnconfirmedCopies POSTs whose answers were all lost), and a
// reply's parts are queued all or none. The counter-tests run the drain
// as it was before v5.2.0 (plain resend after any failure, six tries, no lost-answer
// bound, take-then-put-back) on the same scripts and show the checks catch it.
#include <unity.h>

#include <deque>
#include <functional>
#include <map>
#include <new>
#include <random>
#include <string>
#include <vector>

#include "nimbus/net/tg_reply_drain.h"

using namespace nimbus::net;

void setUp() {}
void tearDown() {}

namespace {

struct Item {
  std::string text;
  uint8_t tries = 0;   // the old drain's counter (the new one keeps TgPartTries beside the queue)
};

// Telegram as the test sees it: what each POST is answered, and what reached the chat.
// An Unconfirmed POST may or may not have landed; `lostLands` says which.
struct FakeTelegram {
  std::vector<TgSend> script;   // per POST, in order; past the end: Ok
  size_t posts = 0;
  bool lostLands = true;
  std::vector<std::string> chat;          // what the owner sees, in order
  std::vector<std::pair<std::string, bool>> postsLog;   // (text, html)
  std::function<void()> duringPost;       // a producer acting while the POST is in flight

  TgSend post(const std::string& text, bool html) {
    postsLog.push_back({text, html});
    if (duringPost) duringPost();
    const TgSend r = posts < script.size() ? script[posts] : TgSend::Ok;
    ++posts;
    if (r == TgSend::Ok || (r == TgSend::Unconfirmed && lostLands)) chat.push_back(text);
    return r;
  }
};

struct Queue {
  std::deque<Item> q;
  size_t depth = 16;
  bool push(const Item& it) {
    if (q.size() >= depth) return false;
    q.push_back(it);
    return true;
  }
  bool pushFront(const Item& it) {
    if (q.size() >= depth) return false;
    q.push_front(it);
    return true;
  }
};

struct Drained {
  std::vector<std::pair<std::string, TgDrainStep>> notes;
};

// The v5.2.0 drain over the fake queue and Telegram.
// `keeps`: engine 2's, which keeps a part that did not leave (lane E2-RPT2).
size_t drainNew(Queue& q, FakeTelegram& tg, TgPartTries& tries, Drained* d = nullptr, bool keeps = false) {
  Item slot;
  tries.stays = keeps && q.depth - q.q.size() >= kTgKeepRoom;
  return drainTgReplies(
      slot, tries,
      [&](Item& out) {
        if (q.q.empty()) return false;
        out = q.q.front();
        return true;
      },
      [&](TgDrainStep) { q.q.pop_front(); },
      [&](const Item& it) { return sendTgPart([&](bool html) { return tg.post(it.text, html); }); },
      [&](const Item& it, TgDrainStep s, const TgPartTries&) {
        if (d) d->notes.push_back({it.text, s});
      });
}

// The drain as it was on rb-main 6d0280e7: take the part, HTML then plain on any
// failure, at most six tries, back to the front on a failure (which can fail on a
// queue a producer refilled meanwhile).
size_t drainOld(Queue& q, FakeTelegram& tg) {
  size_t sent = 0;
  while (!q.q.empty()) {
    Item it = q.q.front();
    q.q.pop_front();
    bool ok = tg.post(it.text, true) == TgSend::Ok;
    if (!ok) ok = tg.post(it.text, false) == TgSend::Ok;
    if (ok) {
      ++sent;
      continue;
    }
    if (++it.tries < 6) {
      q.pushFront(it);
      break;
    }
  }
  return sent;
}

std::vector<Item> parts(int n, const char* tag = "p") {
  std::vector<Item> out;
  for (int i = 0; i < n; ++i) out.push_back({std::string(tag) + std::to_string(i)});
  return out;
}

// The class checks over one run: the chat against the queued parts.
std::string problems(const std::vector<Item>& queued, const FakeTelegram& tg, const std::vector<std::string>& dropped) {
  std::map<std::string, int> copies;
  for (const auto& t : tg.chat) copies[t]++;
  for (const auto& kv : copies)
    if (kv.second > kTgUnconfirmedCopies) return kv.first + " reached the chat " + std::to_string(kv.second) + " times";
  // First appearances in queue order.
  size_t at = 0;
  std::map<std::string, bool> seen;
  for (const auto& t : tg.chat) {
    if (seen[t]) continue;
    seen[t] = true;
    while (at < queued.size() && queued[at].text != t) ++at;
    if (at == queued.size()) return t + " reached the chat out of order";
  }
  for (const auto& it : queued) {
    bool wasDropped = false;
    for (const auto& d : dropped) wasDropped |= d == it.text;
    if (!copies.count(it.text) && !wasDropped) return it.text + " never reached the chat and was not given up";
  }
  return "";
}

// ---- lane E2-PAR1 item 3: one part's close tries on engine 2 (sendTgPartTried) ----------------------------------
// Engine 2 sends a part from the turn on tg_poll, with no queue: up to kTgSendTries tries, a fixed pause between
// them, and no try starts once kTgPartBoundMs have passed since the part's first. A clock seam: each POST takes
// `postMs`, each wait adds what it waits.
struct PartRig {
  std::vector<TgTry> script;   // per POST; past the end: Ok
  uint32_t now = 1000, postMs = 50;
  size_t posts = 0;
  std::vector<uint32_t> waits;
  bool throwOnPost = false;
  TgPartTries t;
  TgPartEnd run() {
    return sendTgPartTried(
        [this]() {
          ++posts;
          now += postMs;
          if (throwOnPost) throw std::bad_alloc();
          return posts <= script.size() ? script[posts - 1] : TgTry{TgSend::Ok, 200, 0};
        },
        [this]() { return now; }, [this](uint32_t ms) { waits.push_back(ms); now += ms; }, t);
  }
};
TgTry notSent() { return TgTry{TgSend::NotSent, 0, 0}; }

void test_e2par1_a_part_that_fails_once_then_goes_out() {
  PartRig r;
  r.script = {notSent()};
  TEST_ASSERT_EQUAL((int)TgPartEnd::Sent, (int)r.run());
  TEST_ASSERT_EQUAL(2, (int)r.posts);
  TEST_ASSERT_EQUAL(1, (int)r.waits.size());
  TEST_ASSERT_EQUAL_UINT32(kTgPartPauseMs, r.waits[0]);
}

void test_e2par1_a_part_that_fails_six_times_is_given_up() {
  PartRig r;
  r.script.assign(10, notSent());
  TEST_ASSERT_EQUAL((int)TgPartEnd::GaveUp, (int)r.run());
  TEST_ASSERT_EQUAL((int)kTgSendTries, (int)r.posts);
}

void test_e2par1_the_20_s_bound_stops_before_the_count() {
  PartRig r;
  r.postMs = 8000;   // each try takes 8 s (a slow connect)
  r.script.assign(10, notSent());
  const uint32_t t0 = r.now;
  TEST_ASSERT_EQUAL((int)TgPartEnd::Bound, (int)r.run());
  TEST_ASSERT_TRUE(r.posts < kTgSendTries);
  TEST_ASSERT_EQUAL(3, (int)r.posts);   // at 0, 8.4 and 16.8 s; at 25.2 s no try starts
  TEST_ASSERT_TRUE(r.now - t0 <= kTgPartBoundMs + r.postMs);
}

void test_e2par1_a_400_is_not_tried_again() {
  PartRig r;
  r.script = {TgTry{TgSend::Refused, 400, 0}};
  TEST_ASSERT_EQUAL((int)TgPartEnd::Refused, (int)r.run());
  TEST_ASSERT_EQUAL(1, (int)r.posts);
  TEST_ASSERT_TRUE(r.waits.empty());
}

void test_e2par1_a_lost_answer_twice_then_stop() {
  PartRig r;
  r.script.assign(10, TgTry{TgSend::Unconfirmed, 0, 0});
  TEST_ASSERT_EQUAL((int)TgPartEnd::LeftAsSent, (int)r.run());
  TEST_ASSERT_EQUAL((int)kTgUnconfirmedCopies, (int)r.posts);   // never a third copy
}

// Lane E2-RPT2 (last reading, X2): the count of lost answers goes on over the tries of one text (sendResultImpl keeps it).
void test_e2rpt2_a_lost_answer_in_an_earlier_try_counts() {
  PartRig first;
  first.postMs = 20000;   // the bound is used up by the one post
  first.script.assign(10, TgTry{TgSend::Unconfirmed, 0, 0});
  TEST_ASSERT_EQUAL((int)TgPartEnd::Bound, (int)first.run());
  TEST_ASSERT_EQUAL(1, (int)first.t.unconfirmed);
  PartRig next;
  next.t.unconfirmed = first.t.unconfirmed;
  next.script = {notSent(), TgTry{TgSend::Unconfirmed, 0, 0}};
  TEST_ASSERT_EQUAL((int)TgPartEnd::LeftAsSent, (int)next.run());
  TEST_ASSERT_EQUAL(2, (int)next.posts);
}

// Lane E2-RPT2 (last reading, X6): Telegram is back after a long outage and the reply queue is still full. Findings of three messages
// wait whole until the two behind the first have room. Red without the question: the first went out, the others were dropped, and
// the findings counted as told.
void test_e2rpt2_findings_wait_for_room_behind_their_first_part() {
  struct Rig {
    size_t room = 0, sent = 0, queued = 0, goes = 99;   // `goes`: that many parts get out at once
    bool refusedNow = false;
    uint8_t unsure = 0, seen = 0;
    bool run(size_t parts) {
      return sendTgResultParts(
          parts, unsure, [this] { return room; },
          [this](size_t i, bool& left, uint8_t& n) {
            if (!i) seen = n;
            else TEST_ASSERT_EQUAL(0, (int)n);   // the count is the first part's
            left = i < goes || refusedNow;
            n = left ? n : n + 1;
            sent += i < goes;
            return i < goes;
          },
          [this, parts](size_t from) { queued += room >= parts - from ? parts - from : 0; });
    }
  };
  Rig full;
  full.room = 1;
  TEST_ASSERT_FALSE(full.run(3));
  TEST_ASSERT_EQUAL(0, (int)(full.sent + full.queued));
  full.room = 2, full.goes = 1;
  TEST_ASSERT_TRUE(full.run(3));
  TEST_ASSERT_EQUAL(1, (int)full.sent);
  TEST_ASSERT_EQUAL(2, (int)full.queued);
  Rig one;   // one message needs no place
  TEST_ASSERT_TRUE(one.run(1));
  TEST_ASSERT_EQUAL(1, (int)one.sent);
  Rig away;
  away.room = 16, away.goes = 0;
  for (int i = 0; i < 2; ++i) TEST_ASSERT_FALSE(away.run(3));
  TEST_ASSERT_EQUAL(1, (int)away.seen);     // the second try starts with the first one's lost answer
  TEST_ASSERT_EQUAL(0, (int)away.queued);
  away.refusedNow = true;                   // a text Telegram refused passes the queue, as before
  TEST_ASSERT_TRUE(away.run(3));
  TEST_ASSERT_EQUAL(3, (int)away.queued);
}

// X7: the memory runs out while findings are handed over. Before the first part is out nothing is counted and they wait. Behind it they
// wait too, so the rest is not lost, and the first part goes out once more at most, as after a lost answer.
void test_e2rpt2_findings_wait_when_the_memory_runs_out() {
  for (const size_t at : {(size_t)0, (size_t)1, (size_t)2}) {   // the first part's send, the second one's, the queue
    uint8_t unsure = 0;
    int firsts = 0, tries = 0;
    bool taken = false;
    while (!taken && ++tries < 5)
      taken = sendTgResultParts(
          3, unsure, [] { return (size_t)16; },
          [&](size_t i, bool& left, uint8_t&) {
            if (i == at) throw std::bad_alloc();
            firsts += !i;
            return left = !i;   // the second one does not get out, so the queue is asked
          },
          [&](size_t) { throw std::bad_alloc(); });
    TEST_ASSERT_EQUAL(at ? 2 : 0, firsts);
    TEST_ASSERT_EQUAL(at > 0, taken);
    TEST_ASSERT_EQUAL(at ? 2 : 0, (int)unsure);
  }
}

// Lane E2-FBK1 (item 98): Telegram cannot be reached at the moment of an answer. Its parts wait and go out once, in order, and what
// comes after them stays behind them.
struct AnswerRig {
  struct Item {
    std::string text;
    uint8_t unsure = 0;
  };
  std::deque<Item> q;
  nimbus::net::TgHeldChats<16> held{};
  std::vector<std::string> chat;    // what Telegram took, each time it did
  std::vector<TgSend> script;       // the next posts' answers; then by `up`
  bool up = true;
  size_t posts = 0, room = 16;
  uint32_t ms = 0;
  TgPartTries front;
  TgSend post(const std::string& t) {
    ++posts;
    TgSend r = up ? TgSend::Ok : TgSend::NotSent;
    if (!script.empty()) r = script.front(), script.erase(script.begin());
    if (r == TgSend::Ok || r == TgSend::Unconfirmed) chat.push_back(t);   // no answer came: it may be there
    return r;
  }
  void drain() {   // the device's drainReplyQueue
    front.stays = true;
    Item slot;
    drainTgReplies(
        slot, front,
        [this](Item& i) {
          if (q.empty()) return false;
          i = q.front();
          if (!front.tries) front.unconfirmed = i.unsure;
          return true;
        },
        [this](TgDrainStep) { held.left(), q.pop_front(); }, [this](const Item& i) { return post(i.text); },
        [](const Item&, TgDrainStep, const TgPartTries&) {});
    if (q.empty()) front = TgPartTries();
  }
  TgAnswerPart answer(const std::string& t, bool mayWait = true, const char* to = "1001") {
    return sendTgAnswerPart(
        mayWait, [&] { return held.has(to); }, [this] { drain(); },
        [&](uint8_t& unsure) {
          TgPartTries tries;
          const TgPartEnd e = sendTgPartTried([&] { return TgTry{post(t), 0, 0}; }, [this] { return ms; }, [this](uint32_t w) { ms += w; }, tries);
          unsure = tries.unconfirmed;
          return e;
        },
        [&](uint8_t unsure) {
          if (q.size() >= room) return false;
          q.push_back(Item{t, unsure});
          held.add(to);
          return true;
        });
  }
};
void test_fbk1_an_answer_waits_until_telegram_can_be_reached() {
  AnswerRig r;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Out, (int)r.answer("a1"));
  r.up = false;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("a2"));
  const size_t posts = r.posts;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("a3"));
  TEST_ASSERT_TRUE_MESSAGE(r.posts <= posts + 1, "no close tries of its own while one waits before it");
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("b1"));   // the next message's
  TEST_ASSERT_EQUAL(1, (int)r.chat.size());
  r.up = true;
  TEST_ASSERT_EQUAL_MESSAGE((int)TgAnswerPart::Out, (int)r.answer("c1"), "those that wait first, then this one at once");
  const std::vector<std::string> want{"a1", "a2", "a3", "b1", "c1"};
  TEST_ASSERT_TRUE(want == r.chat);
  r.drain();
  TEST_ASSERT_EQUAL_MESSAGE(5, (int)r.chat.size(), "each of them once");
}
// failures-NA-5: one chat that Telegram limits holds no other chat's answers.
void test_fbk1_an_answer_waits_only_behind_its_own_chat() {
  AnswerRig r;
  r.up = false;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("group 1", true, "-100"));
  r.up = true;
  r.script = {TgSend::NotSent};   // the group's part, still limited, if it were asked first
  const size_t posts = r.posts;
  const TgAnswerPart mine = r.answer("mine", true, "1001");
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Out, (int)mine);
  TEST_ASSERT_TRUE(r.chat == std::vector<std::string>{"mine"});
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)(r.posts - posts), "its own post and one more try");
  TEST_ASSERT_EQUAL_MESSAGE((int)TgAnswerPart::Out, (int)r.answer("group 2", true, "-100"), "in order behind the waiting one");
  const std::vector<std::string> want{"mine", "group 1", "group 2"};
  TEST_ASSERT_TRUE(want == r.chat);
  r.up = false;   // three chats wait: each leaves with its own part
  for (const char* to : {"-100", "1001", "-100"}) TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("x", true, to));
  r.script = {TgSend::Ok};
  r.drain();   // the group's first one is out, its second still waits
  r.script = {TgSend::Ok};
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Out, (int)r.answer("other", true, "3003"));
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("y", true, "-100"));
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("y", true, "1001"));
}
void test_fbk1_what_does_not_wait() {
  AnswerRig r;
  r.up = false;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Lost, (int)r.answer("report", false));   // the results follow by themselves
  TEST_ASSERT_TRUE(r.q.empty());
  r.script = {TgSend::Refused};
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Lost, (int)r.answer("not for Telegram"));
  TEST_ASSERT_TRUE(r.q.empty());
  r.room = 1;
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("a1"));
  TEST_ASSERT_EQUAL((int)TgAnswerPart::Lost, (int)r.answer("a2"));   // no place
  r.room = 16;
  TEST_ASSERT_EQUAL_MESSAGE((int)TgAnswerPart::Lost, (int)r.answer("report", false), "never past an answer that waits");
  r.up = true;
  r.drain();
  TEST_ASSERT_EQUAL(1, (int)r.chat.size());
}
// A post whose answer was lost may be in the chat: at most one more goes out, now or after the wait.
void test_fbk1_an_unsure_part_goes_out_twice_at_most() {
  for (const TgSend later : {TgSend::Ok, TgSend::Unconfirmed}) {
    AnswerRig r;
    r.up = false;
    r.script = {TgSend::Unconfirmed};
    TEST_ASSERT_EQUAL((int)TgAnswerPart::Waits, (int)r.answer("a1"));
    r.script = {later};
    r.drain();
    r.up = true;
    r.drain();
    TEST_ASSERT_EQUAL(2, (int)r.chat.size());
    TEST_ASSERT_TRUE(r.q.empty());
  }
}

void test_e2par1_a_429_waits_its_retry_after_only_inside_the_bound() {
  PartRig shortWait;
  shortWait.script = {TgTry{TgSend::NotSent, 429, 3}};
  TEST_ASSERT_EQUAL((int)TgPartEnd::Sent, (int)shortWait.run());
  TEST_ASSERT_EQUAL(2, (int)shortWait.posts);
  TEST_ASSERT_EQUAL_UINT32(3000, shortWait.waits[0]);
  PartRig longWait;
  longWait.script = {TgTry{TgSend::NotSent, 429, 30}};
  TEST_ASSERT_EQUAL((int)TgPartEnd::RateLimited, (int)longWait.run());
  TEST_ASSERT_EQUAL(1, (int)longWait.posts);
  TEST_ASSERT_TRUE(longWait.waits.empty());
}

// A device-memory failure is a std::bad_alloc, a type: it is never a TgSend answer, so it leaves at once for the
// engine's memory end (lane E2-M1), with no try after it.
void test_e2par1_the_retry_after_is_read_from_its_field() {
  TEST_ASSERT_EQUAL_UINT32(5, tgRetryAfterS(R"({"ok":false,"error_code":429,"description":"Too Many Requests: retry after 9","parameters":{"retry_after":5}})"));
  TEST_ASSERT_EQUAL_UINT32(0, tgRetryAfterS(R"({"ok":false,"error_code":429,"description":"retry after 9"})"));
  TEST_ASSERT_EQUAL_UINT32(0, tgRetryAfterS(""));
  TEST_ASSERT_EQUAL_UINT32(0, tgRetryAfterS(nullptr));
}

// Review par-behaviour-3: a 429 is known as one from its status line alone, even when the response buffer cannot be
// had (no body, so no retry_after): it is not tried again blindly 400 ms later; and each POST starts with no status.
void test_e2par1_a_429_with_no_body_is_known_and_not_tried_blindly() {
  TgSendSeen seen;
  seen.connected = seen.wroteAll = true;
  seen.status = 429;
  const TgTry t = tgTryOf(seen, nullptr);
  TEST_ASSERT_EQUAL((int)TgSend::NotSent, (int)t.r);
  TEST_ASSERT_EQUAL(429, t.status);
  TEST_ASSERT_EQUAL_UINT32(0, t.retryAfterS);
  TEST_ASSERT_EQUAL_UINT32(4, tgTryOf(seen, R"({"ok":false,"parameters":{"retry_after":4}})").retryAfterS);
  PartRig r;
  r.script = {t};
  TEST_ASSERT_EQUAL((int)TgPartEnd::RateLimited, (int)r.run());
  TEST_ASSERT_EQUAL(1, (int)r.posts);
  TgSendSeen none;   // a POST that never connected: no status, whatever an earlier POST saw
  TEST_ASSERT_EQUAL(0, tgTryOf(none, nullptr).status);
}

void test_e2par1_a_memory_failure_is_not_tried_again_here() {
  PartRig r;
  r.throwOnPost = true;
  bool thrown = false;
  try {
    (void)r.run();
  } catch (const std::bad_alloc&) {
    thrown = true;
  }
  TEST_ASSERT_TRUE(thrown);
  TEST_ASSERT_EQUAL(1, (int)r.posts);
}

// The worst time one part holds tg_poll: the bound plus one try, whatever the answers. A reply of N parts: at most N
// times that (the reply ends at the first part that does not go out).
void test_e2par1_property_one_part_never_holds_tg_poll_past_the_bound_and_one_try() {
  std::mt19937 rng(91);
  const TgTry kinds[] = {notSent(), TgTry{TgSend::Unconfirmed, 0, 0}, TgTry{TgSend::NotSent, 429, 1},
                         TgTry{TgSend::NotSent, 429, 19}, TgTry{TgSend::Ok, 200, 0}};
  for (int run = 0; run < 2000; ++run) {
    PartRig r;
    r.postMs = 50 + rng() % 31000;   // up to a whole device try (two 10 s connects, 0.4 s, a 10 s answer)
    for (int i = 0; i < 8; ++i) r.script.push_back(kinds[rng() % 5]);
    const uint32_t t0 = r.now;
    (void)r.run();
    TEST_ASSERT_TRUE(r.posts <= kTgSendTries);
    TEST_ASSERT_TRUE_MESSAGE(r.now - t0 <= kTgPartBoundMs + r.postMs, "held past the bound and one try");
  }
}

}  // namespace

// ---- one attempt ----------------------------------------------------------------------

static void test_classify_reads_what_the_post_proved() {
  TEST_ASSERT_EQUAL(TgSend::NotSent, classifyTgSend({false, false, 0}));
  TEST_ASSERT_EQUAL(TgSend::NotSent, classifyTgSend({true, false, 0}));   // a short write
  TEST_ASSERT_EQUAL(TgSend::Unconfirmed, classifyTgSend({true, true, 0}));
  TEST_ASSERT_EQUAL(TgSend::Ok, classifyTgSend({true, true, 200}));
  TEST_ASSERT_EQUAL(TgSend::Refused, classifyTgSend({true, true, 400}));
  TEST_ASSERT_EQUAL(TgSend::Refused, classifyTgSend({true, true, 403}));
  TEST_ASSERT_EQUAL(TgSend::NotSent, classifyTgSend({true, true, 429}));
  TEST_ASSERT_EQUAL(TgSend::Unconfirmed, classifyTgSend({true, true, 500}));   // a gateway may answer
  TEST_ASSERT_EQUAL(TgSend::Unconfirmed, classifyTgSend({true, true, 502}));   // after Telegram took it
}

// Lane E2-PROG1: which sends left the device, over every TgSend value (a 429 and a short write did not).
static void test_which_sends_left_the_device() {
  const struct {
    TgSend r;
    bool left;
  } rows[] = {{TgSend::Ok, true}, {TgSend::Refused, true}, {TgSend::Unconfirmed, true}, {TgSend::NotSent, false}};
  for (const auto& row : rows) TEST_ASSERT_EQUAL(row.left, tgSendLeftDevice(row.r));
  TEST_ASSERT_FALSE(tgSendLeftDevice(classifyTgSend({true, true, 429})));
  TEST_ASSERT_FALSE(tgSendLeftDevice(classifyTgSend({true, false, 0})));
  TEST_ASSERT_TRUE(tgSendLeftDevice(classifyTgSend({true, true, 0})));
}

static void test_plain_follows_only_a_refused_html() {
  for (TgSend first : {TgSend::Ok, TgSend::Refused, TgSend::NotSent, TgSend::Unconfirmed}) {
    FakeTelegram tg;
    tg.script = {first, TgSend::Ok};
    const TgSend r = sendTgPart([&](bool html) { return tg.post("x", html); });
    const size_t want = first == TgSend::Refused ? 2 : 1;
    TEST_ASSERT_EQUAL(want, tg.postsLog.size());
    TEST_ASSERT_TRUE(tg.postsLog[0].second);
    if (want == 2) TEST_ASSERT_FALSE(tg.postsLog[1].second);
    TEST_ASSERT_EQUAL(first == TgSend::Refused ? TgSend::Ok : first, r);
  }
}

static void test_a_lost_answer_is_resent_once_at_most() {
  Queue q;
  for (auto& it : parts(3)) q.push(it);
  FakeTelegram tg;
  tg.script = std::vector<TgSend>(20, TgSend::Unconfirmed);   // every answer lost
  TgPartTries tries;
  Drained d;
  for (int i = 0; i < 10 && !q.q.empty(); ++i) drainNew(q, tg, tries, &d);
  TEST_ASSERT_TRUE(q.q.empty());
  TEST_ASSERT_EQUAL(6, tg.posts);   // two POSTs per part, never a plain one
  for (const auto& p : tg.postsLog) TEST_ASSERT_TRUE(p.second);
  TEST_ASSERT_EQUAL(TgDrainStep::LeaveAsSent, d.notes.back().second);
}

static void test_counter_old_drain_sends_a_lost_part_a_dozen_times() {
  Queue q;
  for (auto& it : parts(1)) q.push(it);
  FakeTelegram tg;
  tg.script = std::vector<TgSend>(40, TgSend::Unconfirmed);
  for (int i = 0; i < 10 && !q.q.empty(); ++i) drainOld(q, tg);
  TEST_ASSERT_EQUAL(12, tg.posts);
  TEST_ASSERT_FALSE(problems(parts(1), tg, {}).empty());   // the check sees it
}

static void test_not_sent_is_retried_in_front_then_given_up_after_six() {
  Queue q;
  for (auto& it : parts(2)) q.push(it);
  FakeTelegram tg;
  tg.script = std::vector<TgSend>(6, TgSend::NotSent);
  TgPartTries tries;
  Drained d;
  int drains = 0;
  while (!q.q.empty() && drains < 20) {
    drainNew(q, tg, tries, &d);
    ++drains;
  }
  TEST_ASSERT_EQUAL(6, drains);   // five retries, then p0 given up and p1 out in the same drain
  TEST_ASSERT_EQUAL(1, tg.chat.size());
  TEST_ASSERT_EQUAL_STRING("p1", tg.chat[0].c_str());
  TEST_ASSERT_EQUAL(TgDrainStep::GiveUp, d.notes.back().second);
  for (int i = 0; i < 6; ++i) TEST_ASSERT_EQUAL_STRING("p0", tg.postsLog[i].first.c_str());
}

// Lane E2-RPT2 (review W1): what did not reach Telegram waits for as long as Telegram is away, and goes out once, in its place. Its
// failed tries stay above 0, so no send() inside a turn tries it meanwhile, and they take nothing from the tries of a refusal.
static void test_a_part_that_did_not_leave_waits_until_telegram_is_back() {
  Queue q;
  for (auto& it : parts(2)) q.push(it);
  FakeTelegram tg;
  tg.script = std::vector<TgSend>(300, TgSend::NotSent);
  TgPartTries tries;
  Drained d;
  for (int i = 0; i < 300; ++i) {
    TEST_ASSERT_EQUAL(0, drainNew(q, tg, tries, &d, true));
    TEST_ASSERT_EQUAL(1, tries.tries);
  }
  TEST_ASSERT_EQUAL(2, drainNew(q, tg, tries, &d, true));
  TEST_ASSERT_EQUAL(0, tries.tries);
  TEST_ASSERT_TRUE(tg.chat == (std::vector<std::string>{"p0", "p1"}));
  for (const auto& n : d.notes) TEST_ASSERT_EQUAL(TgDrainStep::Retry, n.second);
  // Refused after it (each try is the HTML and its plain copy): dropped after its own tries, as before.
  Queue bad;
  bad.push(Item{"bad"});
  FakeTelegram no;
  no.script = std::vector<TgSend>(3, TgSend::NotSent);
  no.script.resize(40, TgSend::Refused);
  int drains = 0;
  for (; !bad.q.empty() && drains < 30; ++drains) drainNew(bad, no, tries, &d, true);
  TEST_ASSERT_EQUAL(3 + kTgSendTries - 1, drains);
  TEST_ASSERT_EQUAL(TgDrainStep::GiveUp, d.notes.back().second);
}

// With the queue nearly full the oldest part is given up as before, and only until there is room again: a line that comes late in a
// long outage is still taken.
static void test_a_nearly_full_queue_gives_up_its_oldest_part() {
  Queue q;
  for (auto& it : parts(16)) q.push(it);
  FakeTelegram tg;
  tg.script = std::vector<TgSend>(100, TgSend::NotSent);
  TgPartTries tries;
  Drained d;
  while (tg.posts < 100) drainNew(q, tg, tries, &d, true);
  TEST_ASSERT_EQUAL(q.depth - kTgKeepRoom, q.q.size());
  TEST_ASSERT_EQUAL_STRING("p4", q.q.front().text.c_str());
  while (!q.q.empty()) drainNew(q, tg, tries, &d, true);
  TEST_ASSERT_EQUAL(12, tg.chat.size());
  TEST_ASSERT_EQUAL_STRING("p15", tg.chat.back().c_str());
}

// The part being sent stays in the queue: a producer that fills the queue during its
// POST cannot push it out, and it still goes before the parts queued after it.
static void test_a_failed_part_keeps_its_place_when_the_queue_fills_meanwhile() {
  Queue q;
  q.depth = 4;
  for (auto& it : parts(2)) q.push(it);
  FakeTelegram tg;
  tg.script = {TgSend::NotSent};
  int added = 0;
  tg.duringPost = [&] {
    while (q.push(Item{"late" + std::to_string(added)})) ++added;
  };
  TgPartTries tries;
  drainNew(q, tg, tries);
  tg.duringPost = nullptr;
  while (!q.q.empty()) drainNew(q, tg, tries);
  TEST_ASSERT_EQUAL_STRING("p0", tg.chat[0].c_str());
  TEST_ASSERT_EQUAL_STRING("p1", tg.chat[1].c_str());
  TEST_ASSERT_EQUAL(4, tg.chat.size());
}

static void test_counter_old_put_back_loses_the_part_on_a_refilled_queue() {
  Queue q;
  q.depth = 4;
  for (auto& it : parts(2)) q.push(it);
  FakeTelegram tg;
  tg.script = {TgSend::NotSent, TgSend::NotSent};   // the HTML POST and its plain resend
  int added = 0;
  tg.duringPost = [&] {
    while (q.push(Item{"late" + std::to_string(added)})) ++added;
  };
  drainOld(q, tg);
  tg.duringPost = nullptr;
  while (!q.q.empty()) drainOld(q, tg);
  bool p0 = false;
  for (const auto& t : tg.chat) p0 |= t == "p0";
  TEST_ASSERT_FALSE(p0);   // dropped without a log line or a give-up
}

// One random script: the class problems of the v5.2.0 drain (which == 0) or the old one.
static std::string runScript(const std::vector<TgSend>& script, bool lands, const std::vector<Item>& queued, int which) {
  Queue q;
  for (const auto& it : queued) q.push(it);
  FakeTelegram tg;
  tg.script = script;
  tg.lostLands = lands;
  TgPartTries tries;
  Drained d;
  for (int i = 0; i < 60 && !q.q.empty(); ++i) {
    if (which == 0) drainNew(q, tg, tries, &d);
    else drainOld(q, tg);
  }
  TEST_ASSERT_TRUE(q.q.empty());
  std::vector<std::string> dropped;
  for (const auto& n : d.notes)
    // Given up, or left as probably delivered after two lost answers (when those
    // POSTs really were lost, the part is not in the chat: the bound's price).
    if (n.second == TgDrainStep::GiveUp || n.second == TgDrainStep::LeaveAsSent) dropped.push_back(n.first);
  return problems(queued, tg, dropped);
}

static TgSend randomAnswer(std::mt19937& rng) {
  const int r = (int)(rng() % 10);
  return r < 5 ? TgSend::Ok : r < 7 ? TgSend::Unconfirmed : r < 8 ? TgSend::Refused : TgSend::NotSent;
}

// The property over random answers and lost-answer outcomes: the class checks hold for
// the v5.2.0 drain on every script, and fail for the old one on some.
static void test_property_random_answers() {
  std::mt19937 rng(20261119);
  int oldBroken = 0;
  for (int run = 0; run < 400; ++run) {
    std::vector<TgSend> script;
    for (int i = 0; i < 40; ++i) script.push_back(randomAnswer(rng));
    const bool lands = rng() % 2;
    const std::vector<Item> queued = parts(1 + (int)(rng() % 6));
    const std::string why = runScript(script, lands, queued, 0);
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
    if (!runScript(script, lands, queued, 1).empty()) ++oldBroken;
  }
  TEST_ASSERT_TRUE(oldBroken > 0);
}

// ---- queuing a reply --------------------------------------------------------------------

static void test_parts_are_queued_all_or_none() {
  Queue q;
  for (auto& it : parts(13, "old")) q.push(it);   // 3 slots left
  const std::vector<Item> reply = parts(5, "r");
  int waits = 0;
  const bool ok = queueTgParts(
      reply.size(), [&] { return q.depth - q.q.size(); }, [&](size_t i) { return q.push(reply[i]); },
      [&] { return ++waits < 3; });
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_EQUAL(13, q.q.size());   // none of the five
  TEST_ASSERT_EQUAL(3, waits);
  // Room made while it waits (the consumer took parts out): all five go in.
  const bool ok2 = queueTgParts(
      reply.size(), [&] { return q.depth - q.q.size(); }, [&](size_t i) { return q.push(reply[i]); },
      [&] {
        q.q.pop_front();
        q.q.pop_front();
        return true;
      });
  TEST_ASSERT_TRUE(ok2);
  TEST_ASSERT_EQUAL(16, q.q.size());
  TEST_ASSERT_EQUAL_STRING("r0", q.q[11].text.c_str());
  TEST_ASSERT_EQUAL_STRING("r4", q.q[15].text.c_str());
  TEST_ASSERT_TRUE(queueTgParts(0, [] { return (size_t)0; }, [](size_t) { return false; }, [] { return false; }));
}

static void test_counter_part_by_part_queuing_keeps_a_torn_reply() {
  Queue q;
  for (auto& it : parts(13, "old")) q.push(it);
  size_t queued = 0;
  for (const auto& it : parts(5, "r"))
    if (q.push(it)) ++queued;
  TEST_ASSERT_EQUAL(3, queued);   // the old send(): three parts in, false returned
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_classify_reads_what_the_post_proved);
  RUN_TEST(test_which_sends_left_the_device);
  RUN_TEST(test_plain_follows_only_a_refused_html);
  RUN_TEST(test_a_lost_answer_is_resent_once_at_most);
  RUN_TEST(test_counter_old_drain_sends_a_lost_part_a_dozen_times);
  RUN_TEST(test_not_sent_is_retried_in_front_then_given_up_after_six);
  RUN_TEST(test_a_part_that_did_not_leave_waits_until_telegram_is_back);
  RUN_TEST(test_a_nearly_full_queue_gives_up_its_oldest_part);
  RUN_TEST(test_a_failed_part_keeps_its_place_when_the_queue_fills_meanwhile);
  RUN_TEST(test_counter_old_put_back_loses_the_part_on_a_refilled_queue);
  RUN_TEST(test_property_random_answers);
  RUN_TEST(test_parts_are_queued_all_or_none);
  RUN_TEST(test_counter_part_by_part_queuing_keeps_a_torn_reply);
  RUN_TEST(test_e2par1_a_part_that_fails_once_then_goes_out);
  RUN_TEST(test_e2par1_a_part_that_fails_six_times_is_given_up);
  RUN_TEST(test_e2par1_the_20_s_bound_stops_before_the_count);
  RUN_TEST(test_e2par1_a_400_is_not_tried_again);
  RUN_TEST(test_e2par1_a_lost_answer_twice_then_stop);
  RUN_TEST(test_e2rpt2_a_lost_answer_in_an_earlier_try_counts);
  RUN_TEST(test_e2rpt2_findings_wait_for_room_behind_their_first_part);
  RUN_TEST(test_e2rpt2_findings_wait_when_the_memory_runs_out);
  RUN_TEST(test_fbk1_an_answer_waits_until_telegram_can_be_reached);
  RUN_TEST(test_fbk1_an_answer_waits_only_behind_its_own_chat);
  RUN_TEST(test_fbk1_what_does_not_wait);
  RUN_TEST(test_fbk1_an_unsure_part_goes_out_twice_at_most);
  RUN_TEST(test_e2par1_a_429_waits_its_retry_after_only_inside_the_bound);
  RUN_TEST(test_e2par1_the_retry_after_is_read_from_its_field);
  RUN_TEST(test_e2par1_a_429_with_no_body_is_known_and_not_tried_blindly);
  RUN_TEST(test_e2par1_a_memory_failure_is_not_tried_again_here);
  RUN_TEST(test_e2par1_property_one_part_never_holds_tg_poll_past_the_bound_and_one_try);
  return UNITY_END();
}
