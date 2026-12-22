#pragma once
// Lane E2-PHO1, part three: D and I, the prefix property and every photo's stated form, over the whole matrix: every
// wire (Anthropic by id, Anthropic inline, OpenAI, Mistral, routed to each upstream, Z.ai) x the card present or absent
// x the cache lifetime 5 or 60 minutes x photo counts 1 to 25 x ids fresh or past the provider's expiry x the owner's
// setting 2 to 6 (on the inline wires, where it applies), with restarts and cold gaps on the way.
namespace photo_budget_tests {
inline void run4();

struct Leg {
  Opts o;
  bool expiry = false;   // gaps past the provider's expiry on the way
};

// The view order (tx::visiblePhotos): the arriving message's photos, then the earlier messages newest first, each in
// its own order.
inline std::vector<int> earlierOrder(const Chat& c, int earlier) {
  std::vector<int> order;
  const int newest = earlier ? c.albumOf[earlier - 1] : -1;
  for (int a = newest; a >= 0; --a)
    for (int i = 0; i < earlier; ++i)
      if (c.albumOf[i] == a) order.push_back(i);
  return order;
}
// The earlier photos an inline head shows (the stated form): the newest by view order within the owner's budget, and on
// a floor head within four and within ten with the album.
inline int inlineEarlierCap(const Chat& c, int arriving) {
  int cap = c.o.setting;
  if (routedWire(c.o.wire)) cap = std::min(cap, std::min(4, (int)tx::kFloorPhotosMax - std::min(arriving, 10)));
  return std::max(cap, 0);
}

struct Step {
  uint32_t gap = 60;
  bool cold = false, restart = false;
  int arrive = 0;
};
inline Step stepOf(const Leg& g, Chat& c, uint32_t& seed, int t) {
  seed = seed * 1664525u + 1013904223u;
  const uint32_t r = (seed >> 8) % 20;
  Step s;
  s.gap = 60 + (seed >> 12) % 150;
  const uint32_t lifeS = slotOfWire(g.o.wire) == caps::Slot::OpenAI ? 1800u : g.o.cacheMin * 60u;   // E2-PHO2: at least 30 minutes there
  if (r == 0) s.gap = lifeS + 120, s.cold = true;
  if (g.expiry && (t == 6 || t == 14)) s.gap = ip::kUploadExpiryE2S, s.cold = true;   // past the provider's expiry, every leg
  if (r == 1) s.gap = lifeS + 120, s.cold = true;
  if (r == 2 && !g.o.noCard && t > 0) s.restart = true;
  static const int kAlbums[] = {1, 1, 2, 3, 5, 1, 0, 0, 0, 2};
  s.arrive = std::min(kAlbums[(seed >> 16) % 10], 25 - c.photos);
  return s;
}

// Every photo's form in this request against the stated one; the count of earlier images.
inline void checkStated(const Chat& c, const std::string& body, int arriving, const char* where) {
  const int earlier = c.photos - arriving;
  for (int i = earlier; i < c.photos; ++i)
    expectForm(c, body, i, c.o.wire == Wire::Zai ? Form::Line : idWire(c.o.wire) ? Form::Id : Form::Pixels, where);
  if (idWire(c.o.wire) && c.o.noCard) {   // review 5: a held id needs no card; no copy, so never inline
    for (int i = 0; i < earlier; ++i)
      TEST_ASSERT_TRUE_MESSAGE(c.formIn(body, i) != Form::Pixels, where);
    return;
  }
  if (c.o.wire == Wire::Zai || c.o.noCard) {
    for (int i = 0; i < earlier; ++i) expectForm(c, body, i, Form::Line, where);
    return;
  }
  if (!inlineWire(c.o.wire)) return;   // by id: the warm and cold rules below
  const std::vector<int> order = earlierOrder(c, earlier);
  const int cap = inlineEarlierCap(c, arriving);
  for (size_t k = 0; k < order.size(); ++k) expectForm(c, body, order[k], (int)k < cap ? Form::Pixels : Form::Line, where);
}

// Photo i's newest id reached the provider's 100-minute rule (it cannot be uploaded again with no card).
inline bool idAged(const Chat& c, int i) {
  const auto id = c.ids.find(refOf(i));
  if (id == c.ids.end()) return true;
  const auto at = c.uploadedMs.find(id->second);
  return at == c.uploadedMs.end() || c.b->ms - at->second >= 100u * 60u * 1000u;
}
// By id: at a cold open the newest twenty; while warm nothing leaves (unless past the warm maximum) and nothing returns.
inline void checkById(const Chat& c, const std::vector<Form>& prev, const std::vector<Form>& now, const Step& s, int arriving,
                      const char* where) {
  const int earlier = c.photos - arriving;
  int images = 0;
  for (int i = 0; i < earlier; ++i) images += isImage(now[i]);
  char msg[200];
  std::snprintf(msg, sizeof msg, "%s: %d earlier photos by id", where, images);
  if (s.cold && !c.o.noCard) TEST_ASSERT_EQUAL_MESSAGE(std::min(earlier, 20), images, msg);
  if (s.cold && c.o.noCard) TEST_ASSERT_TRUE_MESSAGE(images <= std::min(earlier, 20), msg);   // gone ids stay gone
  TEST_ASSERT_TRUE_MESSAGE(images <= 30, msg);
  int prevImages = 0;
  for (const Form f : prev) prevImages += isImage(f);
  if (s.cold || prevImages > 30) return;
  for (int i = 0; i < (int)prev.size(); ++i) {
    if (c.o.noCard && prev[i] == Form::Id && now[i] == Form::Line && idAged(c, i)) continue;   // no card to renew it
    std::snprintf(msg, sizeof msg, "%s: photo %d changed form inside a warm window", where, i);
    TEST_ASSERT_TRUE_MESSAGE(isImage(prev[i]) == isImage(now[i]), msg);
  }
}

// The bytes before the earlier request's newest owner text open the later request, unless one of the named events
// changed a photo's form: by id a cold open (a trim or a renewal); inline the oldest earlier photos leaving the budget
// the turn after an album, or (a floor head) in an album's own turn; no card: an album's photos become lines.
inline bool formsChanged(const std::vector<Form>& prev, const std::vector<Form>& now) {
  for (size_t i = 0; i < prev.size(); ++i)
    if (isImage(prev[i]) != isImage(now[i])) return true;
  return false;
}
// By id while warm: an id that reached the provider's expiry rule (100 minutes since its upload) is replaced even in a
// warm stretch (a known limit: one cache miss per 100 minutes of continuous use; PROGRESS.md item d). Every other id
// stays the same.
inline bool idsChangedByAgeOnly(Chat& c, const std::string& prevBody, const std::string& body, const char* where) {
  bool changed = false;
  for (int i = 0; i < c.photos; ++i) {
    const std::string was = Chat::namedId(prevBody, i), now = Chat::namedId(body, i);
    if (was.empty() || now.empty() || was == now) continue;
    char msg[200];
    std::snprintf(msg, sizeof msg, "%s: photo %d changed its id inside a warm window before the provider's expiry rule", where, i);
    TEST_ASSERT_TRUE_MESSAGE(c.b->ms - c.uploadedMs[was] >= 100u * 60u * 1000u, msg);
    changed = true;
  }
  return changed;
}
inline bool allowedChange(const Chat& c, const Step& s, int prevArrived, int arriving) {
  if (idWire(c.o.wire)) return s.cold || c.o.noCard;   // no card: an aged id leaves (checkById pins which)
  if (c.o.noCard) return prevArrived > 0;
  if (!inlineWire(c.o.wire)) return false;
  return prevArrived > 0 || (routedWire(c.o.wire) && arriving > 0);
}
inline void checkPrefix(const std::string& prevBody, const std::string& prevText, const std::string& body, const char* where) {
  std::string a = photo_tests::stripCacheMarks(prevBody), b = photo_tests::stripCacheMarks(body);
  for (std::string* x : {&a, &b}) {
    const std::string bp = ",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}";   // OpenAI's own marks move too
    for (size_t at = x->find(bp); at != std::string::npos; at = x->find(bp, at)) x->erase(at, bp.size());
    for (const char* k : {"\"max_tokens\":", "\"max_output_tokens\":", "\"max_completion_tokens\":"})
      for (size_t at = x->find(k); at != std::string::npos; at = x->find(k, at)) {
        size_t e = at + std::strlen(k);
        while (e < x->size() && (*x)[e] >= '0' && (*x)[e] <= '9') ++e;
        if (e < x->size() && (*x)[e] == ',') ++e;
        x->erase(at, e - at);
      }
  }
  const size_t at = a.find(prevText);
  TEST_ASSERT_TRUE(at != std::string::npos);
  const size_t open = a.rfind("\"role\":\"user\"", at);
  TEST_ASSERT_TRUE(open != std::string::npos);
  if (b.compare(0, open, a, 0, open) != 0) dump(a + "\n=====\n" + b);
  char msg[200];
  std::snprintf(msg, sizeof msg, "%s: the bytes before the last turn changed", where);
  TEST_ASSERT_TRUE_MESSAGE(b.compare(0, open, a, 0, open) == 0, msg);
}

struct RunState {
  std::string prevBody, prevText;
  std::vector<Form> prev;
  int prevArrived = 0;
  int pairs = 0;
};
inline void legTurn(const Leg& g, Chat& c, RunState& st, const Step& s, int t) {
  if (s.restart) c.restart();
  c.b->advance(s.gap);
  const std::string text = "tq" + std::to_string(t) + "z";
  plain::TurnOutcome out;
  TXB_OK(c.turn(text, out, c.album(s.arrive)));
  const std::string body = c.last();
  std::vector<Form> now;
  for (int i = 0; i < c.photos; ++i) now.push_back(c.formIn(body, i));
  char where[160];
  std::snprintf(where, sizeof where, "%s set %d cache %dm card %d expiry %d turn %d (%d photos)", wireName(g.o.wire),
                g.o.setting, g.o.cacheMin, !g.o.noCard, g.expiry, t, c.photos);
  checkStated(c, body, s.arrive, where);
  if (idWire(g.o.wire)) checkById(c, st.prev, now, s, s.arrive, where);
  const std::vector<Form> head(now.begin(), now.begin() + (long)st.prev.size());
  const bool byAge = idWire(g.o.wire) && !s.cold && !st.prevBody.empty() && idsChangedByAgeOnly(c, st.prevBody, body, where);
  const bool byId = idWire(g.o.wire) && s.cold;   // a cold open may trim and renew
  if (!st.prevBody.empty() && !byAge && !byId && !(formsChanged(st.prev, head) && allowedChange(c, s, st.prevArrived, s.arrive))) {
    checkPrefix(st.prevBody, st.prevText, body, where);
    ++st.pairs;
  }
  st.prevBody = body;
  st.prevText = text;
  st.prev = now;
  st.prevArrived = s.arrive;
}
inline int runLeg(const Leg& g, uint32_t seed) {
  Chat c(g.o);
  RunState st;
  for (int t = 0; t < 40 && (c.photos < 25 || t < 18); ++t) legTurn(g, c, st, stepOf(g, c, seed, t), t);
  TEST_ASSERT_EQUAL_MESSAGE(25, c.photos, "the leg never reached 25 photos");
  return st.pairs;
}

inline void test_every_photo_takes_its_stated_form_and_the_prefix_only_grows() {
  const Wire wires[] = {Wire::AnthropicId,     Wire::AnthropicInline, Wire::OpenAI,        Wire::Mistral,
                        Wire::RoutedAnthropic, Wire::RoutedOpenAI,    Wire::RoutedMistral, Wire::Zai,
                        Wire::OpenAIId};
  int legs = 0, pairs = 0;
  for (Wire w : wires)
    for (uint16_t setting = tx::kPhotosInViewMin; setting <= tx::kPhotosInViewMax; ++setting) {
      if (!inlineWire(w) && setting != tx::kPhotosInViewDefault) continue;   // the setting is the inline heads'
      for (uint16_t cache : {tx::kCacheMinDefault, tx::kCacheMinLong})
        for (bool noCard : {false, true})
          for (bool expiry : {false, true}) {
            if (expiry && !idWire(w)) continue;   // review 5: expiry is the ids'; no id elsewhere
            pairs += runLeg(Leg{Opts{w, setting, cache, noCard}, expiry}, 7u + (uint32_t)legs * 131u);
            ++legs;
          }
    }
  char msg[96];
  std::snprintf(msg, sizeof msg, "E2-PHO1 matrix: %d legs, %d request pairs compared byte for byte", legs, pairs);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE(pairs > legs * 8);
}

inline void run() {
  RUN_TEST(test_the_device_caps_and_every_budget_setting);
  RUN_TEST(test_an_album_never_pushes_an_earlier_photo_out_in_its_turn);
  RUN_TEST(test_the_renewal_cutoff_holds_for_the_whole_turn);
  RUN_TEST(test_every_earlier_photo_goes_by_id_up_to_twenty_at_a_cold_open);
  RUN_TEST(test_an_expired_id_is_uploaded_again_from_the_card);
  RUN_TEST(test_a_restart_names_the_same_ids);
  RUN_TEST(test_a_restart_before_the_clock_keeps_the_stored_ids);
  RUN_TEST(test_the_table_never_evicts_an_id_the_turn_names);
  RUN_TEST(test_a_rate_limited_files_api_is_asked_once_a_turn);
  RUN_TEST(test_a_failed_upload_holds_no_copy_past_the_inline_budget);
  RUN_TEST(test_a_photo_with_no_memory_is_its_line_for_one_request_only);
  RUN_TEST(test_a_refusal_with_photos_is_checked_by_behavior_once);
  RUN_TEST(test_a_size_refusal_sheds_photos_then_still_climbs_the_history);
  RUN_TEST(test_a_fall_over_never_settles_the_refused_heads_photos);
  RUN_TEST(test_a_404_on_a_file_id_uploads_it_again_and_keeps_the_model);
  RUN_TEST(test_a_floor_heads_album_never_fails_the_turn);
  RUN_TEST(test_the_inline_budget_upload_seconds_are_reported);
  RUN_TEST(test_a_long_inline_upload_never_takes_the_answers_time);
  RUN_TEST(test_every_photo_takes_its_stated_form_and_the_prefix_only_grows);
  run4();
}

}  // namespace photo_budget_tests

#include "photo_budget_tests_4.h"
