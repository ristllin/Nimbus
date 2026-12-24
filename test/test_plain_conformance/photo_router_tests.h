#pragma once
// Lane E2-PHO4: photo copies through the Cumulo router, the device's side. The product's engine, planner, wires, photo rule,
// uploader, delete step and copy step against the router's contract (photo_budget_tests.h RouterState, routerAnswers and
// FilesApi::throughRouter; every reason and its status from the generated contract table). A copy lies in Cumulo's account
// at Anthropic or OpenAI under a number that is good for one Cumulo account. As released the router's switch is off, and a
// router of before knows no copies: then every request is what it was.
#include "nimbus/harness/plain/head_slot.h"
#include "photo_form_tests.h"

namespace photo_router_tests {

using namespace photo_form_tests;
using nimbus::orch::RouterAction;
using nimbus::orch::kRouterReasonsE2;

constexpr Wire kCumulo[] = {Wire::CumuloAnthropic, Wire::CumuloOpenAI};
inline Wire direct(Wire w) { return w == Wire::CumuloOpenAI ? Wire::OpenAIId : Wire::AnthropicId; }
// Over OpenAI's limit for bytes, within the room for a first sending: the photos get copies at both.
inline std::vector<tx::Part> three(Chat& c) { return c.album(3, 150000); }
// The same chat on a host that knows no copies behind the router: v6.2.0's device.
inline Opts before(Wire w) { return shipped(w == Wire::CumuloOpenAI ? Wire::RoutedOpenAI : Wire::RoutedAnthropic); }
inline int numbersIn(const Chat& c, const std::string& body) {
  int n = 0;
  for (int i = 0; i < c.photos; ++i) n += Chat::namedId(body, i).rfind("cph1_", 0) == 0;
  return n;
}
inline int imagesOf(const Chat& c, const std::string& body) {
  int n = 0;
  for (int i = 0; i < c.photos; ++i) n += c.image(body, i);
  return n;
}

inline void test_which_head_has_which_home() {
  struct Head {
    const char *slot, *model;
    int home;
  };
  const Head heads[] = {{"anthropic", "claude-sonnet-5-5", 0},          {"openai", "gpt-5.6-luna", 1},
                        {"cumulo", "anthropic/claude-sonnet-5-5", 2},   {"cumulo", "openai/gpt-5.6-luna", 3},
                        {"cumulo", "mistral/mistral-large-4-0", -1},    {"cumulo", "zai/glm-5.3", -1},
                        {"mistral", "mistral-large-4-0", -1},           {"zai", "glm-5.3", -1},
                        {"openai", "gpt-5.5", -1},                      {"cumulo", "openai/gpt-5.5", 3}};
  plain::SlotSettings set;   // the head as the device builds it
  set.routerHost = txb::kRouterHost;
  for (const Head& h : heads) {
    plain::HeadSlot s;
    TXB_OK(plain::headSlotFor(set, h.slot, h.model, s));
    TEST_ASSERT_EQUAL_MESSAGE(h.home, plain::photoHomeOfHead(s.provider, s.model, s.endpoint.routed, s.dialect), h.model);
  }
}

// ---- the switch on ------------------------------------------------------------------------------------------------------
inline void test_through_the_router_the_reply_waits_for_no_upload_either() {
  const Path paths[] = {{Wire::CumuloAnthropic, 1, 80000, true, "one photo"},
                        {Wire::CumuloAnthropic, 4, 150000, true, "600,000 B together"},
                        {Wire::CumuloOpenAI, 4, 100000, false, "at the limit"},
                        {Wire::CumuloOpenAI, 4, 100001, true, "just over the limit"}};
  for (const Path& p : paths)
    for (int w = 0; w < (int)When::kCount; ++w) onePath(p, (When)w);
}

// A copy changes how a photo travels, not how many are shown: message by message the photos in view are those of a host
// that sends bytes (v6.2.0), whatever copies are held.
// Also once a routed head's requests may be larger (kRoutedBudgetLift).
struct Lifted {
  explicit Lifted(bool on) { nimbus::orch::setRoutedBudgetLiftForTest(on ? 1 : 0); }
  ~Lifted() { nimbus::orch::setRoutedBudgetLiftForTest(-1); }
};
inline void photosInViewStay(Wire w, bool lift) {
  const Lifted lifted(lift);
  Chat now(shipped(w)), was(before(w));
  was.b->viewCap.routedIds = false;
  int named = 0;
  for (int t = 0; t < 14; ++t) {
    plain::TurnOutcome out;
    for (Chat* c : {&now, &was}) {
      ip::loseKeptIdsForTest();   // one table for both chats: each finds its own again in its head.json
      c->b->advance(t % 5 == 4 ? 7200 : 60);
      TXB_OK(c->b->powerCycle());
      const std::vector<tx::Part> parts = t % 3 == 2 ? std::vector<tx::Part>{} : c->album(t % 4 == 3 ? 3 : 1, 90000);
      TXB_OK(c->turn("message " + std::to_string(t), out, parts));
      (void)copyAll(*c);
    }
    for (int i = 0; i < now.photos; ++i)
      TEST_ASSERT_EQUAL_MESSAGE(was.image(was.last(), i), now.image(now.last(), i), wireName(w));
    TEST_ASSERT_EQUAL(0, numbersIn(was, was.last()));
    named += numbersIn(now, now.last());
  }
  TEST_ASSERT_TRUE_MESSAGE(named > 20, "the copies were not used");
}
inline void test_the_photos_in_view_stay_as_many_as_they_were() {
  for (Wire w : kCumulo)
    for (const bool lift : {false, true}) photosInViewStay(w, lift);
}

// ---- a router of before the copies, and one whose switch is off ------------------------------------------------------------
// The requests are byte for byte those of a host that knows no copies there; one upload is refused, once a day, and after the
// reply, also for an album past the room for a first sending.
inline void asBefore(Wire w, bool old, bool lift) {
  const Lifted lifted(lift);
  Chat now(shipped(w));
  now.router.old = old, now.router.off = !old;
  Chat was(before(w));
  was.b->viewCap.routedIds = false;
  const int photos[] = {5, 0, 2, 1, 0, 3, 0, 0};
  const size_t size[] = {190000, 0, 80000, 150000, 0, 200000, 0, 0};
  for (size_t t = 0; t < 8; ++t) {
    plain::TurnOutcome out;
    for (Chat* c : {&now, &was}) {
      std::vector<tx::Part> parts;
      if (photos[t]) parts = c->album(photos[t], size[t]);
      TXB_OK(c->turnWith("message " + std::to_string(t), out, std::move(parts), {sp::call("clock_now"), sp::say("ok")}));
      TEST_ASSERT_EQUAL_MESSAGE(t > 0 && c == &now, c->attempts, "an upload before the reply");
      (void)copyAll(*c);
      c->b->advance(60);
    }
  }
  const auto &a = now.b->model.requests(), &b = was.b->model.requests();
  TEST_ASSERT_EQUAL(b.size(), a.size());
  for (size_t i = 0; i < a.size(); ++i) {
    TEST_ASSERT_TRUE_MESSAGE(a[i].body == b[i].body, (std::string(wireName(w)) + ", request " + std::to_string(i)).c_str());
    TEST_ASSERT_EQUAL_STRING(b[i].req.path.c_str(), a[i].req.path.c_str());
    TEST_ASSERT_EQUAL(b[i].req.headers.size(), a[i].req.headers.size());
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, now.attempts, "more than one upload a day");
  now.b->advance(86400);
  plain::TurnOutcome out;
  TXB_OK(now.turn("a day later", out, now.album(1, 450000)));
  (void)copyAll(now);
  TEST_ASSERT_EQUAL(2, now.attempts);
}
inline void test_with_an_old_router_or_the_switch_off_every_request_is_as_before() {
  for (Wire w : kCumulo)
    for (const bool old : {true, false})
      for (const bool lift : {false, true}) asBefore(w, old, lift);
}

// The router is rolled back, or its switch goes off, while the chat names its copies: one refused request, then the photos
// as bytes in the same turn, and no number from then on; the deletions a newer router takes go on with the switch off.
inline void test_a_rollback_costs_one_refused_request() {
  for (Wire w : kCumulo)
    for (const bool old : {true, false}) {
      Chat c(shipped(w));
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, three(c)));
      TEST_ASSERT_EQUAL(3, copyAll(c));
      TXB_OK(c.turn("and now?", out));
      TEST_ASSERT_EQUAL(3, numbersIn(c, c.last()));
      c.router.old = old, c.router.off = !old;
      for (int t = 0; t < 3; ++t) {
        c.b->advance(60);
        TXB_OK(c.turnWith("again", out, {}, {sp::call("clock_now"), sp::say("ok")}));
        TEST_ASSERT_TRUE(out.delivered);
        allAre(c, c.last(), 0, 3, Form::Pixels, old ? "an older router" : "the switch off");
        (void)copyAll(c);
      }
      TEST_ASSERT_EQUAL_MESSAGE(1, c.router.refusedRequests, "a number was sent again");
      TEST_ASSERT_EQUAL_MESSAGE(1, c.router.refusedUploads, "more than one upload a day");
      TEST_ASSERT_TRUE(c.b->engine->head()->refusedPhotos.empty());   // no photo is blamed
      FilesApi api(c);
      api.drain();
      for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL(old ? 1 : 0, api.copiesOf(refOf(i)));   // an old router deletes nothing: day 28
    }
}

// The provider's own 404 behind the router has no reason (a copy that expired or was deleted there): the numbers are forgotten,
// and the round goes once more with the bytes.
inline void test_the_providers_own_404_behind_the_router() {
  for (Wire w : kCumulo) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    TEST_ASSERT_EQUAL(3, copyAll(c));
    const size_t from = c.b->model.requests().size();
    TXB_OK(c.turnWith("and now?", out, {}, {goneAtProvider(w == Wire::CumuloOpenAI), sp::say("ok")}));
    TEST_ASSERT_TRUE(out.delivered);
    TEST_ASSERT_EQUAL(from + 2, c.b->model.requests().size());
    allAre(c, c.last(), 0, 3, Form::Pixels, wireName(w));
    TEST_ASSERT_EQUAL(3, copyAll(c));
  }
}

// The router does not know a number and goes on not knowing any, while it takes every upload (a switch that goes off in one of
// its processes before the other; a provider that refuses the model to a key and takes its files): each message costs one
// refused request at most and is answered with the bytes, whatever the photos weigh; no copy is made before the reply.
inline void test_numbers_refused_while_uploads_are_taken() {
  struct Case {
    int photos;
    size_t each;
    bool held;   // their copies are held when it begins; else the photos arrive in it
  };
  const Case cases[] = {{4, 140000, true}, {4, 160000, true}, {4, 200000, true}, {5, 190000, false}, {10, 110000, false}};
  for (Wire w : kCumulo)
    for (const Case& k : cases) {
      Chat c(shipped(w));
      plain::TurnOutcome out;
      const auto lose = [&] { c.router.nameReason = "image_file_unknown", c.router.nameTimes = -1; };
      if (!k.held) lose();
      TXB_OK(c.turn("look", out, c.album(k.photos, k.each)));
      TEST_ASSERT_TRUE_MESSAGE(out.delivered, "the album's own message");
      TEST_ASSERT_EQUAL(0, c.attempts);
      TEST_ASSERT_EQUAL(k.photos, copyAll(c));
      lose();
      for (int t = 0; t < 3; ++t) {
        c.b->advance(60);
        const int attempts = c.attempts, refused = c.router.refusedRequests;
        const size_t from = c.b->model.requests().size();
        TXB_OK(c.turn("and now?", out));
        const std::string what = std::string(wireName(w)) + ", " + std::to_string(k.photos) + " x " + std::to_string(k.each);
        TEST_ASSERT_TRUE_MESSAGE(out.delivered, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(refused + 1, c.router.refusedRequests, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(from + 2, c.b->model.requests().size(), what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(attempts, c.attempts, "an upload before the reply");
        TEST_ASSERT_EQUAL_MESSAGE(0, numbersIn(c, c.last()), what.c_str());
        TEST_ASSERT_TRUE_MESSAGE(imagesOf(c, c.last()) >= 4, what.c_str());
        (void)copyAll(c);
      }
    }
}
// And no model choice moves for a photo: the ladder that answers for a model the router does not offer has no step for it.
inline void test_a_number_is_no_reason_to_change_the_model() {
  const char* picked = "anthropic/claude-sonnet-5-5";
  for (const char* reason : {"image_file_unknown", "image_source_not_allowed"}) {
    int status = 0;
    (void)routerBody(reason, status);
    const plain::RouterStep s = plain::routerLadderStep({status, reason, "words nobody reads", picked, picked}, "", "openai/gpt-5.6");
    TEST_ASSERT_TRUE_MESSAGE(s.next.empty() && !s.movesPick, reason);
  }
  const plain::RouterStep s = plain::routerLadderStep({404, "unknown_provider", "", picked, picked}, "", "openai/gpt-5.6");
  TEST_ASSERT_TRUE(s.movesPick);   // what it is for
}

// ---- every reason of the contract ------------------------------------------------------------------------------------------
enum class After : uint8_t { Closed, Passed, Waits };   // the home for a day; this photo (until the next message); all, a while
inline After afterUpload(const std::string& reason, int http, bool retryable) {
  for (const char* r : {"missing_router_key", "invalid_router_key", "unknown_provider", "endpoint_not_allowed", "photo_copies_off",
                        "account_suspended", "model_not_priced", "native_tool_not_metered", "image_file_unknown",
                        "credits_or_subscription_required", "insufficient_credits", "insufficient_credits_for_call",
                        "budget_exceeded"})
    if (reason == r) return After::Closed;
  if (http == 502 || http == 504) return After::Passed;   // the provider gave the router no answer: a copy may lie there
  return retryable || http == 429 || http >= 500 ? After::Waits : After::Passed;
}
inline void test_every_reason_on_an_upload() {
  for (const auto& r : kRouterReasonsE2) {
    if (std::string(r.reason) == "funding_cap_reached") continue;   // a 402 of the platform's: only a model request gets it
    Chat c(shipped(Wire::CumuloAnthropic));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    c.router.uploadReason = r.reason;
    c.router.retryAfterMs = r.retryable ? 90000 : 0;   // longer than the device's own first wait
    TEST_ASSERT_FALSE_MESSAGE(c.copyStep(), r.reason);
    TEST_ASSERT_EQUAL_MESSAGE(1, c.attempts, r.reason);
    const After want = afterUpload(r.reason, r.http, r.retryable);
    c.router.uploadReason.clear();
    if (want == After::Waits) {
      TEST_ASSERT_FALSE_MESSAGE(due(c), r.reason);
      c.b->advance(r.retryable ? 89 : 59);
      TEST_ASSERT_FALSE_MESSAGE(due(c), "asked again before the wait it named");
      c.b->advance(1);
      TEST_ASSERT_EQUAL_MESSAGE(3, copyAll(c), r.reason);
    } else {
      c.b->advance(3600);
      TEST_ASSERT_EQUAL_MESSAGE(want == After::Closed ? 0 : 2, copyAll(c), r.reason);   // passed: the ones behind it
    }
    TXB_OK(c.turn("and now?", out));   // the chat itself goes on: nothing about a copy holds the head
    TEST_ASSERT_TRUE_MESSAGE(out.delivered && !out.parkHost, r.reason);
    TEST_ASSERT_EQUAL_MESSAGE(3, imagesOf(c, c.last()), r.reason);
    TEST_ASSERT_EQUAL_MESSAGE(want == After::Closed ? 0 : want == After::Passed ? 2 : 3, numbersIn(c, c.last()), r.reason);
  }
}

// Uploads are closed for the key, the copies it holds are still good (402 for a photo over 1 MiB): they go on being named, and
// the photo without one goes as bytes.
inline void test_held_numbers_are_named_while_no_upload_is_taken() {
  for (Wire w : kCumulo) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    TEST_ASSERT_EQUAL(3, copyAll(c));
    c.router.uploadReason = "credits_or_subscription_required";
    TXB_OK(c.turn("one more", out, c.album(1, 150000)));
    TEST_ASSERT_EQUAL(0, copyAll(c));
    TXB_OK(c.turn("and now?", out));
    allAre(c, c.last(), 0, 3, Form::Id, wireName(w));
    allAre(c, c.last(), 3, 4, Form::Pixels, wireName(w));
    TEST_ASSERT_EQUAL(0, c.router.refusedRequests);
  }
}

inline void test_every_reason_on_a_deletion() {
  for (const auto& r : kRouterReasonsE2) {
    Chat c(shipped(Wire::CumuloAnthropic));
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    TEST_ASSERT_EQUAL(3, copyAll(c));
    (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});
    TEST_ASSERT_EQUAL(3, (int)pv::pendingUploadDeletes());
    c.router.deleteReason = r.reason;
    c.router.retryAfterMs = r.retryable ? 95000 : 0;
    const pv::ProviderDeps pd = api.deps();
    (void)pv::uploadDeleteStep(pd, c.b->ms);
    const bool again = r.retryable || r.http == 429 || r.http >= 500;
    TEST_ASSERT_EQUAL_MESSAGE(again ? 3 : 2, (int)pv::pendingUploadDeletes(), r.reason);
    TEST_ASSERT_EQUAL_MESSAGE(!again, pv::uploadDeleteDue(c.b->ms), r.reason);
    if (!again) continue;
    const uint32_t wait = r.retryable ? 95000 : 60000;   // the wait it names, else the device's own
    TEST_ASSERT_FALSE_MESSAGE(pv::uploadDeleteDue(c.b->ms + wait - 1), r.reason);
    TEST_ASSERT_TRUE_MESSAGE(pv::uploadDeleteDue(c.b->ms + wait), r.reason);
    c.router.deleteReason.clear();
    c.b->ms += wait;
    for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE_MESSAGE(pv::uploadDeleteStep(pd, c.b->ms), r.reason);
    for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_MESSAGE(0, api.copiesOf(refOf(i)), r.reason);
  }
}

// The wait the router names is the least one: a home that stays closed is asked ever more rarely, a photo's copy and a
// deletion alike.
inline void test_the_named_wait_does_not_stop_the_doubling() {
  struct Case {
    const char* reason;
    uint32_t named;
    uint32_t minutes[6];
  };
  const Case cases[] = {{"provider_disabled", 300000, {5, 10, 20, 30, 30, 30}},
                        {"router_internal_error", 30000, {1, 2, 4, 8, 16, 30}},
                        {"photo_delete_pending", 60000, {1, 2, 4, 8, 16, 30}},
                        {"rate_limited", 7200000, {30, 30, 30, 30, 30, 30}}};
  for (const Case& k : cases)
    for (const bool deletion : {false, true}) {
      Chat c(shipped(Wire::CumuloAnthropic));
      FilesApi api(c);
      const pv::ProviderDeps pd = api.deps();
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, three(c)));
      if (deletion) {
        TEST_ASSERT_EQUAL(3, copyAll(c));
        (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});
      }
      c.router.retryAfterMs = k.named;
      (deletion ? c.router.deleteReason : c.router.uploadReason) = k.reason;
      for (const uint32_t m : k.minutes) {
        if (deletion) TEST_ASSERT_FALSE(pv::uploadDeleteStep(pd, c.b->ms));
        else TEST_ASSERT_FALSE(c.copyStep());
        c.b->advance(m * 60 - 1);
        TEST_ASSERT_FALSE_MESSAGE(deletion ? pv::uploadDeleteDue(c.b->ms) : due(c), k.reason);
        c.b->advance(1);
        TEST_ASSERT_TRUE_MESSAGE(deletion ? pv::uploadDeleteDue(c.b->ms) : due(c), k.reason);
      }
    }
}

// Uploads refused until their wait is long, then /clear: no deletion of the conversation waits for that, whether the /clear
// queues it, a summary queued it before, or the queue is full and it takes another's place. One that is refused starts a wait
// of its own, at 60 s.
enum class Queued : uint8_t { ByTheClear, InAFullQueue, ByASummary, kCount };
inline void clearAfterRefusedUploads(Wire w, Queued how) {
  const std::string what = std::string(wireName(w)) + ", case " + std::to_string((int)how);
  Chat c(shipped(w));
  c.b->compactFirst = false;
  FilesApi api(c);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, three(c)));
  TEST_ASSERT_EQUAL(3, copyAll(c));
  TXB_OK(c.turn("one more", out, c.album(1, 150000)));
  talk(c, 14);
  c.router.uploadReason = "provider_disabled", c.router.retryAfterMs = 300000;
  c.failStatus = 529;   // a direct key's
  for (int i = 0; i < 4; ++i) {
    while (!due(c)) c.b->advance(60);
    TEST_ASSERT_FALSE(c.copyStep());
  }
  if (how == Queued::ByASummary) compactNow(c);
  for (int i = 0; how == Queued::InAFullQueue && i < 64; ++i) {
    ip::keepFileId("2002", "pw" + std::to_string(i), "other" + std::to_string(i), c.b->ms, false);
    ip::dropPhoto("2002", "pw" + std::to_string(i));
  }
  const int before = (int)pv::pendingUploadDeletes();
  TEST_ASSERT_EQUAL_MESSAGE(how == Queued::ByASummary ? 3 : how == Queued::InAFullQueue ? 64 : 0, before, what.c_str());
  TEST_ASSERT_FALSE_MESSAGE(before && pv::uploadDeleteDue(c.b->ms), "nothing waits: the case proves nothing");
  c.b->advance(1);
  (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});
  TEST_ASSERT_TRUE_MESSAGE(pv::uploadDeleteDue(c.b->ms), what.c_str());
  c.router.deleteReason = "photo_delete_pending", c.router.retryAfterMs = 0;
  api.down[c.homeNow()] = 529;
  TEST_ASSERT_FALSE(pv::uploadDeleteStep(api.deps(), c.b->ms));
  TEST_ASSERT_FALSE_MESSAGE(pv::uploadDeleteDue(c.b->ms + 59999), what.c_str());
  TEST_ASSERT_TRUE_MESSAGE(pv::uploadDeleteDue(c.b->ms + 60000), what.c_str());
}
inline void test_a_clear_does_not_wait_for_refused_uploads() {
  for (Wire w : {Wire::CumuloAnthropic, Wire::CumuloOpenAI, Wire::AnthropicId, Wire::OpenAIId})
    for (int how = 0; how < (int)Queued::kCount; ++how) clearAfterRefusedUploads(w, (Queued)how);
}

// A request that names photos is refused with each reason once. The two that are about the number: the numbers are forgotten
// and the round goes once more with the bytes. Any other: the numbers stay good, whatever becomes of the request.
inline void test_every_reason_on_a_request_that_names_photos() {
  for (Wire w : kCumulo)
    for (const auto& r : kRouterReasonsE2) {
      Chat c(shipped(w));
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, three(c)));
      TEST_ASSERT_EQUAL(3, copyAll(c));
      const std::string first = c.ids[refOf(0)];
      c.router.nameReason = r.reason;
      const size_t from = c.b->model.requests().size();
      (void)c.turnWith("and now?", out, {}, {sp::say("ok"), sp::say("ok"), sp::say("ok")});
      c.script.clear();
      const std::string reason = r.reason;
      const bool unknown = reason == "image_file_unknown" || reason == "image_source_not_allowed";
      TEST_ASSERT_EQUAL_MESSAGE(unknown, ip::heldFileId(c.b->chatKey, refOf(0), c.b->ms).empty(), r.reason);
      if (!unknown) continue;
      TEST_ASSERT_TRUE_MESSAGE(out.delivered, r.reason);
      TEST_ASSERT_EQUAL_MESSAGE(from + 2, c.b->model.requests().size(), r.reason);
      allAre(c, c.last(), 0, 3, Form::Pixels, r.reason);
      TEST_ASSERT_EQUAL_MESSAGE(3, copyAll(c), r.reason);
      TEST_ASSERT_TRUE_MESSAGE(c.ids[refOf(0)] != first, r.reason);
    }
}

// ---- keys, accounts and homes ------------------------------------------------------------------------------------------------
// The key is revoked in the middle: the chat is told and parked as for any request; another key of the same account names the
// same numbers and uploads nothing; another account's key is answered 404 once, and its copies are its own.
inline void test_a_key_revoked_in_the_middle() {
  for (Wire w : kCumulo)
    for (const bool sameAccount : {true, false}) {
      Chat c(shipped(w));
      FilesApi api(c);
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, three(c)));
      TEST_ASSERT_TRUE(c.copyStep());
      const std::string revoked = c.b->headKeyText;
      c.router.revoked.insert(revoked);
      TEST_ASSERT_EQUAL(0, copyAll(c));   // refused: no more uploads with this key
      TEST_ASSERT_EQUAL(1, c.uploads);
      (void)c.turn("hello?", out);
      c.script.clear();
      TEST_ASSERT_TRUE_MESSAGE(out.parkHost, "a revoked key is the head's own refusal");
      c.setKey(sameAccount ? "ck-one-second" : "ck-two-first");
      const size_t from = c.b->model.requests().size();
      TXB_OK(c.turn("and now?", out));
      TEST_ASSERT_TRUE(out.delivered);
      TEST_ASSERT_EQUAL_MESSAGE(from + (sameAccount ? 1 : 2), c.b->model.requests().size(), wireName(w));
      TEST_ASSERT_EQUAL(sameAccount ? 1 : 0, numbersIn(c, c.last()));
      TEST_ASSERT_EQUAL_MESSAGE(sameAccount ? 2 : 3, copyAll(c), "a new key asks for uploads again");
      TXB_OK(c.turn("good", out));
      TEST_ASSERT_EQUAL(3, numbersIn(c, c.last()));
      namesOnlyLiving(c, api, c.b->model.requests().size() - 1, wireName(w));
    }
}

// One chat goes from a direct key to a Cumulo key and back: a copy at each, each named and deleted at its own home with its
// own key; the way back uploads nothing.
inline void test_a_chat_between_a_direct_key_and_a_cumulo_key() {
  for (Wire w : kCumulo) {
    Chat c(shipped(direct(w)));
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    TEST_ASSERT_EQUAL(3, copyAll(c));
    c.switchTo(w);
    TXB_OK(c.turn("through Cumulo", out));
    allAre(c, c.last(), 0, 3, Form::Pixels, "the first message there");
    TEST_ASSERT_EQUAL(3, copyAll(c));
    TXB_OK(c.turn("again", out));
    TEST_ASSERT_EQUAL(3, numbersIn(c, c.last()));
    c.switchTo(direct(w));
    TXB_OK(c.turn("and back", out));
    allAre(c, c.last(), 0, 3, Form::Id, "back on the direct key");
    TEST_ASSERT_EQUAL(0, numbersIn(c, c.last()));
    TEST_ASSERT_EQUAL(0, copyAll(c));
    TEST_ASSERT_EQUAL(6, c.uploads);
    for (int i = 0; i < 3; ++i)
      for (int home : {homeOfWire(w), homeOfWire(direct(w))}) TEST_ASSERT_EQUAL(1, api.copiesOf(refOf(i), home));
    powerCut(c);   // head.json names both sets
    (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});   // /clear
    api.drain();
    for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_MESSAGE(0, api.copiesOf(refOf(i)), "a copy outlived the /clear");
    TEST_ASSERT_EQUAL(3, api.askedAt[homeOfWire(w)]);
    TEST_ASSERT_EQUAL(3, api.askedAt[homeOfWire(direct(w))]);
  }
}

// The router keeps a copy 28 days, not 30: from 20 minutes before that on its number is not named, and a new copy is made.
inline void test_a_number_is_named_for_28_days() {
  for (Wire w : kCumulo) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, three(c)));
    TEST_ASSERT_EQUAL(3, copyAll(c));
    c.b->advance(27u * 86400u);
    TXB_OK(c.turn("day 27", out));
    TEST_ASSERT_EQUAL(3, numbersIn(c, c.last()));
    for (const bool restarted : {false, true}) {
      if (restarted) powerCut(c);
      c.b->advance(restarted ? 28u * 86400u : 86400u);
      TXB_OK(c.turn("past it", out));
      TEST_ASSERT_EQUAL(0, numbersIn(c, c.last()));
      TEST_ASSERT_EQUAL(0, c.router.refusedRequests);
      TEST_ASSERT_EQUAL(3, copyAll(c));
    }
  }
}

// ---- head.json -----------------------------------------------------------------------------------------------------------------
// The table holds what head.json can name, 96 copies over all four homes and 48 at one: past that the one used longest ago
// goes and is deleted there. So the restart after it knows every copy there is, and /clear ends them all.
inline std::string photoOf(int home, int i) {
  char ref[20];
  std::snprintf(ref, sizeof ref, "p%016x", 256 * home + i);
  return ref;
}
// One copy made at `home` now, in the account and in the table.
inline void copyNow(Chat& c, int home, int i, const std::string& chat) {
  const std::string file = (home % 2 ? "file-" : "file_") + std::string(20, 'x') + std::to_string(home * 100 + i);
  const std::string id = home < 2 ? file : FilesApi::numberOf(file);
  c.account[id] = Chat::Copy{photoOf(home, i), c.keyAt(home), c.b->epoch, false, home};
  ip::openIds({(uint8_t)home, 500u + home, 300000, c.b->ms, c.b->epoch});
  ip::keepFileId(chat, photoOf(home, i), id, c.b->ms, false);
}
inline int livingAt(const Chat& c, const FilesApi& api, int home) {
  int n = 0;
  for (const auto& a : c.account) n += a.second.home == home && api.lives(a.first);
  return n;
}
inline void test_the_96_most_recent_copies_of_all_homes() {
  Chat c(shipped(Wire::CumuloAnthropic));
  FilesApi api(c);
  TXB_OK(c.b->boot());
  for (int i = 0; i < 30; ++i)
    for (int home = 0; home < 4; ++home) {
      c.b->advance(1);
      copyNow(c, home, i, c.b->chatKey);
    }
  TEST_ASSERT_EQUAL(96, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL(24, (int)pv::pendingUploadDeletes());
  api.drain();
  const std::vector<std::string> rec = ip::keptIdsRecord(c.b->chatKey, c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(96, (int)rec.size());
  size_t longest = 0;
  for (const std::string& e : rec) longest = std::max(longest, e.size());
  for (int home = 0; home < 4; ++home) TEST_ASSERT_EQUAL_MESSAGE(24, livingAt(c, api, home), "not the most recently used of all homes");
  TEST_ASSERT_TRUE(longest <= tx::kHeadMaxString);
  TEST_ASSERT_TRUE(longest >= 120);   // the longest number was in it
  for (size_t i = 1; i < rec.size(); ++i) TEST_ASSERT_TRUE(rec[i - 1].back() <= rec[i].back());   // home by home, Anthropic's first
  c.b->engine->head()->keptIds = rec;
  TXB_OK(c.b->log->writeHead(*c.b->engine->head()));
  c.restart();
  (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});   // /clear
  api.drain();
  for (int home = 0; home < 4; ++home) TEST_ASSERT_EQUAL_MESSAGE(0, livingAt(c, api, home), "a copy no /clear deletes");
}
// The same for one long chat at one home, on the device and on a Virtual Nimbus with a direct key: 70 photos, no summary yet.
inline void test_a_restart_forgets_no_copy_of_a_long_chat() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId, Wire::CumuloAnthropic, Wire::CumuloOpenAI}) {
    Chat c(shipped(w));
    c.b->compactFirst = false;
    FilesApi api(c);
    plain::TurnOutcome out;
    for (int t = 0; t < 7; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("ten", out, c.album(10, 80000)));
      (void)copyAll(c);
      api.drain();
    }
    const int before = livingAt(c, api, c.homeNow());
    TEST_ASSERT_TRUE_MESSAGE(before >= 40, "the copies were not made");
    powerCut(c);
    (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});   // /clear
    api.drain();
    TEST_ASSERT_EQUAL_MESSAGE(0, livingAt(c, api, c.homeNow()), wireName(w));
  }
}
// Never one the turn in flight names, though it is the one used longest ago; and with every place pinned the new copy serves
// its turn and goes at its end.
inline void test_the_turn_in_flight_keeps_its_copies_at_the_bound() {
  Chat c(shipped(Wire::CumuloAnthropic));
  TXB_OK(c.b->boot());
  ip::setPhotoTurn(true);
  std::vector<std::string> named;
  for (int i = 0; i < 48; ++i)
    for (int home = 2; home < 4; ++home) {
      c.b->advance(1);
      copyNow(c, home, i, c.b->chatKey);
      if (i < 24) named.push_back(photoOf(home, i));
    }
  ip::pinFor(c.b->chatKey, named);
  for (int i = 0; i < 48; ++i) c.b->advance(1), copyNow(c, 0, i, c.b->chatKey);
  TEST_ASSERT_EQUAL(96, (int)ip::fileRefCount());
  for (int home = 2; home < 4; ++home) {
    ip::openIds({(uint8_t)home, 500u + home, 300000, c.b->ms, c.b->epoch});
    for (int i = 0; i < 48; ++i)
      TEST_ASSERT_EQUAL_MESSAGE(i >= 24, ip::heldFileId(c.b->chatKey, photoOf(home, i), c.b->ms).empty(), photoOf(home, i).c_str());
  }
  ip::setPhotoTurn(false);
}
// A restore fills free places only: another chat's record finds none, and those copies are deleted.
inline void test_a_restore_keeps_to_the_96() {
  Chat c(shipped(Wire::CumuloAnthropic));
  TXB_OK(c.b->boot());
  for (int i = 0; i < 2; ++i) copyNow(c, 0, i, "2002");
  const std::vector<std::string> theirs = ip::keptIdsRecord("2002", c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(2, (int)theirs.size());
  ip::loseKeptIdsForTest();
  for (int i = 0; i < 47; ++i)
    for (int home = 2; home < 4; ++home) copyNow(c, home, i, c.b->chatKey);
  copyNow(c, 1, 0, c.b->chatKey);   // 95
  ip::restoreKeptIds("2002", theirs, c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(96, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL(1, (int)pv::pendingUploadDeletes());
}
// An entry of a home this release does not know (a later release's) is skipped: not named, not deleted.
inline void test_a_later_releases_home_is_skipped() {
  Chat c(shipped(Wire::CumuloAnthropic));
  TXB_OK(c.b->boot());
  copyNow(c, 3, 0, c.b->chatKey);
  std::string later = ip::keptIdsRecord(c.b->chatKey, c.b->ms, c.b->epoch).at(0);
  const std::string known = later;
  later.back() = '4';
  ip::loseKeptIdsForTest();
  ip::restoreKeptIds(c.b->chatKey, {later, known}, c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(1, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
}

// The way back: v6.1.0 and v6.2.0 read a head.json with copies at the router. Each keeps its own ids, names none it does not
// know and asks for the deletion of none. v6.2.0's reader: image_parts.cpp `recorded` at ff7c0e9b6 (kHomes 2).
inline bool v620Reads(const std::string& e, uint64_t epochNow, unsigned& home) {
  char ref[40], id[96];
  unsigned long long kept = 0, used = 0;
  unsigned long mark = 0;
  home = 0;
  return std::sscanf(e.c_str(), "%39s %95s %llu %llu %lx %u", ref, id, &kept, &used, &mark, &home) >= 5 && home < 2 &&
         kept <= epochNow && used <= epochNow && epochNow - kept < ip::kKeptIdIdleE2Ms / 1000u;
}
inline void test_an_older_release_reads_its_own_ids_and_no_number() {
  const uint64_t now = 2000000000ull;
  ip::loseKeptIdsForTest();
  for (uint8_t home : {2, 3, 1, 0}) {
    ip::openIds({home, 0x1234u + home, 300000, 700000, now});
    for (int i = 0; i < 20; ++i) {
      const std::string file = (home % 2 ? "file-" : "file_") + std::to_string(home) + "x" + std::to_string(i);
      ip::keepFileId("1001", "p" + std::to_string(i), home < 2 ? file : FilesApi::numberOf(file), 700000, false);
    }
  }
  txb::MemFiles files;
  tx::TxLog log(files, "1001");
  tx::HeadState h;
  TXB_OK(log.open(h));
  h.keptIds = ip::keptIdsRecord("1001", 700000, now);
  TEST_ASSERT_EQUAL(80, (int)h.keptIds.size());
  TXB_OK(log.writeHead(h));
  std::string json;
  for (const auto& f : files.files)
    if (has(f.first, "head.json")) json = f.second;
  const v610::Table old = v610::restore(v610::keptIds(json), now + 60, 0x1234u);   // it also checks the lists' and entries' lengths
  TEST_ASSERT_EQUAL(20, (int)old.held.size());
  TEST_ASSERT_EQUAL(0, (int)old.deleted.size());
  for (const std::string& id : old.held) TEST_ASSERT_EQUAL(0, (int)id.rfind("file_0x", 0));
  int at[4] = {0, 0, 0, 0};
  for (const std::string& e : tx::keptIdsOf(files, "1001")) {
    unsigned home = 0;
    if (v620Reads(e, now + 60, home)) ++at[home];
  }
  TEST_ASSERT_EQUAL(20, at[0]);
  TEST_ASSERT_EQUAL(20, at[1]);
  TEST_ASSERT_EQUAL(0, at[2] + at[3]);
}

inline void run() {
  RUN_TEST(test_an_older_release_reads_its_own_ids_and_no_number);
  RUN_TEST(test_which_head_has_which_home);
  RUN_TEST(test_through_the_router_the_reply_waits_for_no_upload_either);
  RUN_TEST(test_the_photos_in_view_stay_as_many_as_they_were);
  RUN_TEST(test_with_an_old_router_or_the_switch_off_every_request_is_as_before);
  RUN_TEST(test_a_rollback_costs_one_refused_request);
  RUN_TEST(test_the_providers_own_404_behind_the_router);
  RUN_TEST(test_numbers_refused_while_uploads_are_taken);
  RUN_TEST(test_a_number_is_no_reason_to_change_the_model);
  RUN_TEST(test_every_reason_on_an_upload);
  RUN_TEST(test_the_named_wait_does_not_stop_the_doubling);
  RUN_TEST(test_held_numbers_are_named_while_no_upload_is_taken);
  RUN_TEST(test_every_reason_on_a_deletion);
  RUN_TEST(test_a_clear_does_not_wait_for_refused_uploads);
  RUN_TEST(test_every_reason_on_a_request_that_names_photos);
  RUN_TEST(test_a_key_revoked_in_the_middle);
  RUN_TEST(test_a_chat_between_a_direct_key_and_a_cumulo_key);
  RUN_TEST(test_a_number_is_named_for_28_days);
  RUN_TEST(test_the_96_most_recent_copies_of_all_homes);
  RUN_TEST(test_a_restart_forgets_no_copy_of_a_long_chat);
  RUN_TEST(test_the_turn_in_flight_keeps_its_copies_at_the_bound);
  RUN_TEST(test_a_restore_keeps_to_the_96);
  RUN_TEST(test_a_later_releases_home_is_skipped);
}

}  // namespace photo_router_tests
