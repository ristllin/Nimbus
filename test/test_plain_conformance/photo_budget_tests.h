#pragma once
// Lane E2-PHO1 (v6.1.0 item H1): photos stay real images. The owner: "I want to keep photos in full not sentences,
// this impacts answer quality significantly... the sentence is a fallback only." Through the plain engine and each
// provider wire with the device's photo caps (orchestrator_plain.cpp deviceViewCapacity), a scripted provider, the
// card's copy (txb::Battery::photoStore) and, on a direct Anthropic key, a fake Files API uploader composed the way the
// device's photo hook composes it (photoFileId, then earlierPhotoFileId).
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "photo_tests.h"
#include "nimbus/orch/request_budget.h"   // the device link's upload and pacing model
#include "providers/image_parts.h"

namespace photo_budget_tests {

namespace tx = nimbus::orch::tx;
namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace caps = nimbus::orch::caps;
namespace ip = agent::providers::imageparts;
using photo_tests::has;
using photo_tests::jpeg;
using photo_tests::pixelsOf;

// The device's caps (orchestrator_plain.cpp deviceViewCapacity), the owner's default budget of 6.
inline plain::ViewCapacity deviceCaps() {
  plain::ViewCapacity v{4, 600000u, 10, 600000u, 10, 2097152u, 1500000u};
  v.earlierCount = tx::kPhotosInViewDefault;
  v.earlierBytes = v.earlierCount * tx::kPhotoPlaceBytes;
  v.fileRefCount = 20;
  v.fileRefTokens = 20 * (uint32_t)tx::kPhotoTokensMax;
  v.routedBytes = 980000;
  return v;
}

// The wires a photo goes out on.
enum class Wire : uint8_t { AnthropicId, AnthropicInline, OpenAI, Mistral, Routed, Zai };
inline const char* wireName(Wire w) {
  static const char* const kNames[] = {"anthropic by id", "anthropic inline", "openai", "mistral", "routed", "zai"};
  return kNames[(int)w];
}
inline txb::Row rowOf(caps::Slot slot, bool routed) {
  for (const txb::Row& r : txb::tableRows())
    if (r.slot == slot && r.routed == routed) return r;
  TEST_FAIL_MESSAGE("no table row for the wire");
  return txb::Row{};
}

// One photo per index: a distinct fill (its pixels are findable in a body) and a ref.
// Fills whose pixels never show up inside another's: a fill's base64 is one 4-character group repeated, so no group may
// be a rotation of another's ('g' and 'v' are: "Z2dn" sits inside "dnZ2dnZ2").
inline char fillOf(int i) {
  static std::string fills;
  if (fills.empty()) {
    std::vector<std::string> taken;
    for (int ch = 33; ch < 127 && fills.size() < 48; ++ch) {
      const std::string g = pixelsOf((char)ch).substr(0, 4);
      bool clash = false;
      for (const std::string& t : taken)
        for (int r = 0; r < 4 && !clash; ++r) clash = (t + t).substr((size_t)r, 4) == g;
      if (clash) continue;
      taken.push_back(g);
      fills += (char)ch;
    }
  }
  return fills[(size_t)i % fills.size()];
}
inline std::string hexOf(int i) {
  char b[16];
  std::snprintf(b, sizeof b, "%08x", 0xa0000000u + (unsigned)i);
  return b;
}
inline std::string refOf(int i) { return "p" + hexOf(i); }

enum class Form : uint8_t { None, Pixels, Id, Line };
inline const char* formName(Form f) {
  static const char* const kNames[] = {"none", "pixels", "id", "line"};
  return kNames[(int)f];
}

// One chat on one wire, with its photos and (on a direct Anthropic key) its uploads.
struct Chat {
  std::unique_ptr<txb::Battery> b;
  Wire wire;
  int photos = 0;
  int uploads = 0;
  std::vector<int> albumOf;   // each photo's message (album) number
  std::map<std::string, std::string> ids;   // ref -> the id of its newest upload
  uint32_t renewTurn = 0, renewMs = 0, lifetimeS = 300;

  explicit Chat(Wire w) : wire(w) {
    ip::loseKeptIdsForTest();
    if (w == Wire::AnthropicId || w == Wire::AnthropicInline) b.reset(new txb::Battery());
    else if (w == Wire::OpenAI) b.reset(new txb::Battery(rowOf(caps::Slot::OpenAI, false)));
    else if (w == Wire::Mistral) b.reset(new txb::Battery(rowOf(caps::Slot::Mistral, false)));
    else if (w == Wire::Routed) b.reset(new txb::Battery(rowOf(caps::Slot::Anthropic, true)));
    else b.reset(new txb::Battery(rowOf(caps::Slot::Zai, false)));
    b->viewCap = deviceCaps();
    if (w == Wire::AnthropicId) b->photoFileId = [this](const std::string& ref, plain::PhotoBytes& px) { byId(ref, px); };
  }
  int upload(nimbus::orch::TurnImages& set) {
    int n = 0;
    for (nimbus::orch::TurnImage& it : set.items) {
      ++uploads;
      it.fileId = "file_" + it.ref + "_" + std::to_string(uploads);
      it.fileHost = "anthropic";
      ids["p" + it.ref] = it.fileId;
      ++n;
    }
    return n;
  }
  // The device's hook (orchestrator_plain.cpp photoFor / earlierById): the held id (renewed only at a cold open), else
  // the card copy uploaded once.
  void byId(const std::string& ref, plain::PhotoBytes& px) {
    if (renewTurn != b->turnNo) {
      renewTurn = b->turnNo;
      renewMs = agent::providers::keptIdRenewAge(b->chatKey, b->ms, lifetimeS * 1000u);
    }
    const auto up = [this](nimbus::orch::TurnImages& set) { return upload(set); };
    px.fileId = agent::providers::photoFileId(b->chatKey, nullptr, ref, up, b->ms, renewMs);
    if (!px.fileId.empty()) return;
    nimbus::orch::TurnImage copy;
    copy.bytes = px.bytes;
    copy.len = px.len;
    copy.mime = px.mime;
    px.fileId = agent::providers::earlierPhotoFileId(b->chatKey, ref, copy, up, b->ms);
  }
  std::vector<tx::Part> album(int n, size_t size = 60000) {
    std::vector<tx::Part> parts;
    const int albumNo = albumOf.empty() ? 0 : albumOf.back() + 1;
    for (int k = 0; k < n; ++k, ++photos) {
      albumOf.push_back(albumNo);
      b->photoStore[refOf(photos)] = jpeg(fillOf(photos), size);
      parts.push_back(photo_tests::photoPart(refOf(photos), size));
    }
    return parts;
  }
  tx::Status turn(const std::string& text, plain::TurnOutcome& out, std::vector<tx::Part> parts = {}) {
    b->model.push(sp::say("ok"));
    return b->owner(text, out, std::move(parts));
  }
  const std::string& last() const { return b->model.requests().back().body; }
  Form formIn(const std::string& body, int i) const {
    if (has(body, pixelsOf(fillOf(i)))) return Form::Pixels;
    if (has(body, "\"file_" + hexOf(i) + "_")) return Form::Id;
    if (has(body, "[photo " + refOf(i))) return Form::Line;
    return Form::None;
  }
  bool image(const std::string& body, int i) const {
    const Form f = formIn(body, i);
    return f == Form::Pixels || f == Form::Id;
  }
  void restart() {
    if (wire == Wire::AnthropicId) ip::loseKeptIdsForTest();   // a power cut loses the RAM table and the queue
    TXB_OK(b->powerCycle());
  }
};

inline void dump(const std::string& body) {
  if (const char* d = std::getenv("PHO_DUMP")) {
    FILE* f = std::fopen(d, "w");
    if (f) std::fwrite(body.data(), 1, body.size(), f), std::fclose(f);
  }
}
inline void expectForm(const Chat& c, const std::string& body, int i, Form want, const char* when) {
  if (c.formIn(body, i) != want) dump(body);
  char msg[200];
  std::snprintf(msg, sizeof msg, "%s, %s: photo %d is %s, wanted %s", wireName(c.wire), when, i, formName(c.formIn(body, i)),
                formName(want));
  TEST_ASSERT_TRUE_MESSAGE(c.formIn(body, i) == want, msg);
}

// ---- A and B: an album never pushes an earlier photo out ------------------------------------------------
// Three earlier photos, then an album of four: the album's request shows all seven as images (today four in all, the
// album's own: the earlier three became their line). One turn later the earlier budget holds: by id all seven, inline
// the newest six (the oldest its line).
inline void test_an_album_never_pushes_an_earlier_photo_out() {
  for (Wire w : {Wire::AnthropicId, Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral}) {
    Chat c(w);
    plain::TurnOutcome out;
    for (int t = 0; t < 3; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("photo " + std::to_string(t), out, c.album(1)));
    }
    c.b->advance(60);
    TXB_OK(c.turn("an album of four", out, c.album(4)));
    const Form want = w == Wire::AnthropicId ? Form::Id : Form::Pixels;
    for (int i = 0; i < 7; ++i) expectForm(c, c.last(), i, want, "the album's turn");
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
    for (int i = 1; i < 7; ++i) expectForm(c, c.last(), i, want, "the turn after the album");
    expectForm(c, c.last(), 0, w == Wire::AnthropicId ? Form::Id : Form::Line, "the turn after the album, the oldest");
  }
}

// ---- A: every earlier photo by its id, up to twenty -----------------------------------------------------
inline void test_every_earlier_photo_goes_by_id_up_to_twenty() {
  Chat c(Wire::AnthropicId);
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("five more", out, c.album(5)));
  }
  c.b->advance(60);
  TXB_OK(c.turn("which one showed the red car?", out));
  for (int i = 0; i < 25; ++i) expectForm(c, c.last(), i, i >= 5 ? Form::Id : Form::Line, "25 photos, 20 by id");
  TEST_ASSERT_EQUAL_MESSAGE(25, c.uploads, "a photo was uploaded twice or not at all");
}

// ---- A: an id the provider no longer holds is uploaded again from the card, never sent inline -------------
inline void test_an_expired_id_is_uploaded_again_from_the_card() {
  Chat c(Wire::AnthropicId);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(2)));
  const std::string first = c.ids[refOf(0)];
  c.b->advance(2 * 3600);   // past the provider's two hours: the conversation is cold anyway
  TXB_OK(c.turn("and the first one again?", out));
  expectForm(c, c.last(), 0, Form::Id, "two hours later");
  TEST_ASSERT_TRUE_MESSAGE(c.ids[refOf(0)] != first && has(c.last(), c.ids[refOf(0)]), "the expired id was named again");
  TEST_ASSERT_EQUAL(4, c.uploads);
}

// ---- A: no id changes inside a warm window ----------------------------------------------------------------
// With the 5-minute lifetime, a turn after 96 minutes is cold: an id that would reach the provider's expiry rule (100
// minutes) inside the next warm stretch is renewed there; the turns every four minutes after it name one id until two
// hours, and the bytes ahead of the closed turns stay byte for byte. Today the id lapses at 100 minutes in a warm
// stretch and the photo flips to inline pixels.
inline void test_no_id_changes_inside_a_warm_window() {
  Chat c(Wire::AnthropicId);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->advance(96 * 60);
  TXB_OK(c.turn("still there?", out));
  const std::string renewed = c.ids[refOf(0)];
  TEST_ASSERT_TRUE(has(c.last(), renewed));
  std::string prev = c.last();
  for (int t = 0; t < 7; ++t) {
    c.b->advance(4 * 60);
    TXB_OK(c.turn("again " + std::to_string(t), out));
    TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "\"file_id\":\"" + renewed + "\""), "the id changed inside a warm window");
    TEST_ASSERT_FALSE(has(c.last(), pixelsOf(fillOf(0))));
    const std::string ahead = photo_tests::aheadOfClosed(prev);
    TEST_ASSERT_TRUE_MESSAGE(photo_tests::stripCacheMarks(photo_tests::fromSystem(c.last())).compare(0, ahead.size(), ahead) == 0,
                             "a warm turn rewrote the bytes ahead of the closed turns");
    prev = c.last();
  }
  TEST_ASSERT_EQUAL(2, c.uploads);
}

// ---- A and I: a restart names the same ids --------------------------------------------------------------
inline void test_a_restart_names_the_same_ids() {
  Chat c(Wire::AnthropicId);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  const std::string before = c.last();
  c.b->advance(60);
  c.restart();
  TXB_OK(c.turn("after the restart", out));
  TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, "a restart uploaded the photos again");
  for (int i = 0; i < 3; ++i) {
    expectForm(c, c.last(), i, Form::Id, "after a restart");
    TEST_ASSERT_TRUE(has(c.last(), c.ids[refOf(i)]));
  }
  const std::string ahead = photo_tests::aheadOfClosed(before);
  TEST_ASSERT_TRUE_MESSAGE(photo_tests::stripCacheMarks(photo_tests::fromSystem(c.last())).compare(0, ahead.size(), ahead) == 0,
                           "a restart inside the warm window rewrote the bytes ahead of the closed turns");
}

// ---- D: prefix stability as a property ---------------------------------------------------------------------
// Over random sequences of photo arrivals, restarts, cold gaps, expiries and head changes, on each wire: between two
// consecutive requests of one conversation that the cache can join (the same head and model, at most the lifetime
// apart), everything before the earlier request's newest owner text opens the later request byte for byte, except
// where the earlier-photo budget let the oldest photos go (counted, and only ever the oldest); no photo ever comes
// back into view once it left it, and no photo changes its id inside a warm window.
inline std::string movingFieldsOut(std::string s) {
  s = photo_tests::stripCacheMarks(s);
  const std::string bp = ",\"prompt_cache_breakpoint\":{\"mode\":\"explicit\"}";   // OpenAI's own marks move too
  for (size_t at = s.find(bp); at != std::string::npos; at = s.find(bp, at)) s.erase(at, bp.size());
  for (const char* k : {"\"max_tokens\":", "\"max_output_tokens\":", "\"max_completion_tokens\":"})
    for (size_t at = s.find(k); at != std::string::npos; at = s.find(k, at)) {
      size_t e = at + std::strlen(k);
      while (e < s.size() && s[e] >= '0' && s[e] <= '9') ++e;
      if (e < s.size() && s[e] == ',') ++e;
      s.erase(at, e - at);
    }
  return s;
}
struct Lcg {
  uint32_t s;
  uint32_t next(uint32_t n) {
    s = s * 1664525u + 1013904223u;
    return (s >> 8) % n;
  }
};
// One turn's event: a cold gap, an expiry, a restart or a head change, and the gap before it.
struct TurnEvent {
  bool cold = false, headChanged = false;
  uint32_t gap = 0;
  int arrive = 0;
};
inline TurnEvent nextEvent(Chat& c, Lcg& r) {
  TurnEvent e;
  const uint32_t ev = r.next(20);
  e.gap = 60 + r.next(180);
  if (ev == 0) e.gap = 2 * 3600, e.cold = true;   // an expiry: every id past the provider's two hours
  else if (ev == 1) e.gap = 400, e.cold = true;    // a cold gap
  else if (ev == 2) c.restart();
  else if (ev == 3 && (c.wire == Wire::AnthropicId || c.wire == Wire::AnthropicInline)) {
    c.b->modelOverride = c.b->modelOverride == "claude-haiku-5-5" ? "claude-sonnet-5-5" : "claude-haiku-5-5";
    e.headChanged = true;
  }
  e.arrive = ev >= 14 ? 1 + (int)r.next(ev == 19 ? 10 : 3) : 0;
  return e;
}
// What the run saw before: each photo's form in the last request, the photos that left view, that request's body.
struct Seen {
  std::vector<Form> forms;
  std::vector<bool> left;
  std::string body;
};
inline bool isImage(Form f) { return f == Form::Pixels || f == Form::Id; }
// A photo that left view: no older message's photo may still be an image.
inline void onlyOldestLeft(const Chat& c, const std::vector<Form>& now, int i, const char* where) {
  char msg[200];
  for (int j = 0; j < i; ++j) {
    std::snprintf(msg, sizeof msg, "%s: photo %d left view while older %d stayed", where, i, j);
    TEST_ASSERT_FALSE_MESSAGE(c.albumOf[j] != c.albumOf[i] && isImage(now[j]), msg);
  }
}
// Each photo's form against the request before: no re-entry, only the oldest message leaves, no id changes when warm.
// True when a photo left view (a budget eviction).
inline bool checkForms(Chat& c, const TurnEvent& e, Seen& seen, const std::vector<Form>& now, const std::string& body,
                       const char* where) {
  bool evicted = false;
  char msg[200];
  seen.left.resize(now.size(), false);
  for (int i = 0; i < (int)seen.forms.size(); ++i) {
    std::snprintf(msg, sizeof msg, "%s: photo %d came back into view", where, i);
    if (!e.headChanged) TEST_ASSERT_FALSE_MESSAGE(seen.left[i] && isImage(now[i]), msg);
    if (isImage(seen.forms[i]) && !isImage(now[i])) {
      seen.left[i] = evicted = true;
      onlyOldestLeft(c, now, i, where);
    }
    const bool warmId = !e.cold && !e.headChanged && seen.forms[i] == Form::Id && now[i] == Form::Id;
    std::snprintf(msg, sizeof msg, "%s: photo %d changed its id inside a warm window", where, i);
    if (warmId) TEST_ASSERT_TRUE_MESSAGE(has(body, c.ids[refOf(i)]) && has(seen.body, c.ids[refOf(i)]), msg);
  }
  return evicted;
}
// Everything before the earlier request's newest owner text opens the later request byte for byte.
inline void checkPrefix(const std::string& prevBody, const std::string& prevText, const std::string& body, const char* where) {
  const std::string a = movingFieldsOut(prevBody), b = movingFieldsOut(body);
  const size_t at = a.find(prevText);
  TEST_ASSERT_TRUE(at != std::string::npos);
  const size_t open = a.rfind("\"role\":\"user\"", at);
  TEST_ASSERT_TRUE(open != std::string::npos);
  if (b.compare(0, open, a, 0, open) != 0) dump(a + "\n=====\n" + b);
  char msg[200];
  std::snprintf(msg, sizeof msg, "%s: the bytes before the last turn changed", where);
  TEST_ASSERT_TRUE_MESSAGE(b.compare(0, open, a, 0, open) == 0, msg);
}
inline void propertyRun(Wire w, uint32_t seed, int& pairs, int& evictions) {
  Chat c(w);
  Lcg r{seed};
  plain::TurnOutcome out;
  Seen seen;
  std::string prevText;
  for (int t = 0; t < 16; ++t) {
    const TurnEvent e = nextEvent(c, r);
    c.b->advance(e.gap);
    const std::string text = "tq" + std::to_string(t) + "z";
    TXB_OK(c.turn(text, out, c.album(e.arrive)));
    const std::string body = c.last();
    std::vector<Form> forms;
    for (int i = 0; i < c.photos; ++i) forms.push_back(c.formIn(body, i));
    char where[96];
    std::snprintf(where, sizeof where, "%s seed %u turn %d", wireName(w), seed, t);
    const bool evicted = checkForms(c, e, seen, forms, body, where);
    evictions += evicted;
    if (!seen.body.empty() && !e.cold && !e.headChanged && !evicted) {
      checkPrefix(seen.body, prevText, body, where);
      ++pairs;
    }
    seen.body = body;
    seen.forms = forms;
    prevText = text;
  }
}

inline void test_the_cached_prefix_only_grows_on_every_wire() {
  for (Wire w : {Wire::AnthropicId, Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral, Wire::Routed, Wire::Zai}) {
    int pairs = 0, evictions = 0;
    for (uint32_t seed : {1u, 7u, 42u, 1234u}) propertyRun(w, seed, pairs, evictions);
    char msg[160];
    std::snprintf(msg, sizeof msg, "%s: %d warm pairs compared, %d budget evictions", wireName(w), pairs, evictions);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(pairs >= 20, msg);
  }
}

// ---- E: refusals decided by status and behavior, never by the message's words ----------------------------
// A request with photos refused with 400, 413 or 422 goes once more with every photo it carried as its line (this turn
// only). Answered: a 413 keeps nothing (the request was too large, not a photo); a 400 or 422 keeps only the photos new
// to the head as refused. Refused again: the turn's normal failure, nothing kept. Never more than one such resend.
inline std::string errBody(const char* type, const char* message) {
  return std::string(R"({"type":"error","error":{"type":")") + type + R"(","message":")" + message + R"("}})";
}
struct RefusalCase {
  int status;
  bool answered;          // the resend is answered
  bool keepsArrival;      // the arriving photo is kept as refused after
};
inline void test_a_refusal_with_photos_is_checked_by_behavior_once() {
  // The messages name no image at all, or name one in words: the decision must not move with them.
  const char* const messages[] = {"tools.0.input_schema: invalid", "The image format is not supported.", "request_too_large"};
  const RefusalCase cases[] = {{400, true, true}, {400, false, false}, {413, true, false}, {413, false, false},
                               {422, true, true}, {422, false, false}};
  for (const RefusalCase& k : cases)
    for (const char* m : messages) {
      Chat c(Wire::AnthropicInline);
      plain::TurnOutcome out;
      TXB_OK(c.turn("first", out, c.album(2)));
      c.b->advance(60);
      c.b->model.push(sp::httpError(k.status, errBody("invalid_request_error", m)));
      if (k.answered) c.b->model.push(sp::say("answered without them"));
      else c.b->model.push(sp::httpError(k.status, errBody("invalid_request_error", m)));
      std::vector<tx::Part> one = c.album(1);
      const size_t before = c.b->model.requests().size();
      (void)c.b->owner("with a new one", out, one);
      char msg[200];
      std::snprintf(msg, sizeof msg, "HTTP %d (%s), resend %s", k.status, m, k.answered ? "answered" : "refused");
      TEST_ASSERT_EQUAL_MESSAGE(before + 2, c.b->model.requests().size(), msg);   // exactly one extra request
      TEST_ASSERT_TRUE_MESSAGE(c.image(c.b->model.requests()[before].body, 2), msg);
      for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Line, msg);
      TEST_ASSERT_EQUAL_MESSAGE(k.answered, out.delivered, msg);
      c.b->advance(60);
      TXB_OK(c.turn("the turn after", out));
      expectForm(c, c.last(), 0, Form::Pixels, msg);   // an earlier photo is never kept refused
      expectForm(c, c.last(), 1, Form::Pixels, msg);
      TEST_ASSERT_TRUE_MESSAGE(k.keepsArrival ? !c.image(c.last(), 2) : c.image(c.last(), 2), msg);
    }
}

// A 404 on a request naming a file id (the provider does not hold it): forgotten, uploaded again from the card, the
// round sent once more by id (never inline). A 404 twice: one extra request only.
inline void test_a_404_on_a_file_id_uploads_it_again() {
  Chat c(Wire::AnthropicId);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->advance(60);
  const std::string first = c.ids[refOf(0)];
  c.b->model.push(sp::httpError(404, errBody("not_found_error", ("File not found: " + first).c_str())));
  c.b->model.push(sp::say("here"));
  const size_t before = c.b->model.requests().size();
  TXB_OK(c.b->owner("again", out));
  TEST_ASSERT_EQUAL(before + 2, c.b->model.requests().size());
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_TRUE(c.ids[refOf(0)] != first);
  expectForm(c, c.last(), 0, Form::Id, "after a 404");
  TEST_ASSERT_FALSE(has(c.last(), first));
  c.b->advance(60);
  c.b->model.push(sp::httpError(404, errBody("not_found_error", "gone")));
  c.b->model.push(sp::httpError(404, errBody("not_found_error", "gone")));
  const size_t before2 = c.b->model.requests().size();
  (void)c.b->owner("and again", out);
  TEST_ASSERT_EQUAL_MESSAGE(before2 + 2, c.b->model.requests().size(), "a second 404 was sent again");
}

// A size refusal on a request naming ids is no id's fault: the resend carries the photos as their line, and the next
// turn names the same ids again (no upload). A 400 whose resend is answered with only earlier photos demoted: their ids
// are uploaded again (one the provider no longer takes was the cause).
inline void test_a_size_refusal_keeps_the_ids_and_a_400_renews_them() {
  for (int status : {413, 400}) {
    Chat c(Wire::AnthropicId);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(2)));
    c.b->advance(60);
    c.b->model.push(sp::httpError(status, errBody("invalid_request_error", "x")));
    c.b->model.push(sp::say("answered"));
    TXB_OK(c.b->owner("again", out));
    TEST_ASSERT_TRUE(out.delivered);
    c.b->advance(60);
    TXB_OK(c.turn("and now", out));
    for (int i = 0; i < 2; ++i) expectForm(c, c.last(), i, Form::Id, status == 413 ? "after a 413" : "after a 400");
    TEST_ASSERT_EQUAL_MESSAGE(status == 413 ? 2 : 4, c.uploads, status == 413 ? "a 413 uploaded the photos again" : "a 400 kept a refused id");
  }
}

// ---- the PSRAM seam: one photo the device has no memory for is its line for that request only ---------------
inline void test_a_photo_with_no_memory_is_its_line_for_one_request_only() {
  Chat c(Wire::AnthropicInline);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  c.b->advance(60);
  c.b->photoBusy[refOf(1)] = 1000;   // every read of this request's turn refused for memory
  TXB_OK(c.turn("next", out));
  c.b->photoBusy.clear();
  expectForm(c, c.last(), 0, Form::Pixels, "beside a photo with no memory");
  expectForm(c, c.last(), 2, Form::Pixels, "beside a photo with no memory");
  TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), 1), "a photo the device had no memory for went out");
  TEST_ASSERT_TRUE(out.delivered);
  c.b->advance(60);
  TXB_OK(c.turn("and now", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "the request after");
}

// ---- I: the form of every photo, by wire, count, arrival or earlier, and the cache setting, across a restart --------
// The stated form: a blind head (Z.ai) its line; by id on a direct Anthropic key the arrival's photos and the newest
// 20 earlier ones; inline the arrival's photos and the newest earlier ones within the owner's budget (6 of 60 KB); a
// routed (floor) head four earlier; the rest their line. The same forms after a restart, on a fresh device (default
// settings and caps).
// The view order (tx::visiblePhotos): the arriving message's photos, then the earlier messages newest first, each in
// its own order.
inline std::vector<int> viewOrder(const Chat& c, int earlier) {
  std::vector<int> order;
  for (int i = earlier; i < c.photos; ++i) order.push_back(i);
  const int newest = earlier ? c.albumOf[earlier - 1] : -1;
  for (int a = newest; a >= 0; --a)
    for (int i = 0; i < earlier; ++i)
      if (c.albumOf[i] == a) order.push_back(i);
  return order;
}
inline Form statedForm(const Chat& c, int i, int earlier) {
  if (c.wire == Wire::Zai) return Form::Line;
  const Form image = c.wire == Wire::AnthropicId ? Form::Id : Form::Pixels;
  if (i >= earlier) return image;
  const int budget = c.wire == Wire::AnthropicId ? 20 : c.wire == Wire::Routed ? 4 : 6;
  const std::vector<int> order = viewOrder(c, earlier);
  const int rank = (int)(std::find(order.begin(), order.end(), i) - order.begin()) - (c.photos - earlier);
  return rank < budget ? image : Form::Line;
}
inline void test_every_photo_takes_its_stated_form_and_keeps_it_across_a_restart() {
  for (Wire w : {Wire::AnthropicId, Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral, Wire::Routed, Wire::Zai})
    for (int total : {1, 4, 6, 7, 20, 21, 25})
      for (int arriving : {0, 1, 5}) {
        if (arriving > total) continue;
        Chat c(w);
        plain::TurnOutcome out;
        for (int done = 0; done < total - arriving;) {   // the earlier photos in albums of up to ten
          const int n = std::min(10, total - arriving - done);
          c.b->advance(60);
          TXB_OK(c.turn("album", out, c.album(n)));
          done += n;
        }
        c.b->advance(60);
        TXB_OK(c.turn("now", out, c.album(arriving)));
        char when[96];
        for (int pass = 0; pass < 2; ++pass) {
          std::snprintf(when, sizeof when, "%d photos, %d arriving%s", total, arriving, pass ? ", after a restart" : "");
          const std::string body = c.last();
          for (int i = 0; i < total; ++i) expectForm(c, body, i, statedForm(c, i, pass ? total : total - arriving), when);
          if (pass) break;
          c.b->advance(60);
          c.restart();
          TXB_OK(c.turn("after", out));
        }
      }
}

// ---- B: what the inline budget costs in upload time, worst case (the device link's model) --------------------------
// Each inline request re-sends its photos' base64: 70,000 B/s and, on a fragmented heap, 2 s plus 0.1 s a 4 KB slice
// (request_budget.h). The figures for the owner: before (4 photos / 600,000 B), the default (6 / 1,500,000 B), and the
// album turn (a 10-photo album of 2,097,152 B beside the default). Never below before: the floor is what the model saw.
inline uint32_t uploadMs(size_t stored, bool fragmented) {
  const size_t b64 = (stored + 2) / 3 * 4;
  return nimbus::orch::roundOverheadMs(nimbus::orch::BudgetLink::Device, b64, fragmented, 0, 0) - nimbus::orch::kBudgetConnectMs;
}
inline void test_the_inline_budget_upload_seconds_are_reported() {
  const size_t before = tx::kInlinePhotoBytesInViewMax, def = tx::kPhotosInViewDefault * tx::kPhotoPlaceBytes;
  const size_t album = 2097152 + def;
  TEST_ASSERT_TRUE(def >= before && tx::kPhotosInViewDefault >= tx::kInlinePhotosInViewMax);
  TEST_ASSERT_TRUE(tx::kPhotosInViewMin * tx::kPhotoPlaceBytes <= before);   // an owner may choose a faster reply
  char msg[240];
  std::snprintf(msg, sizeof msg,
                "E2-PHO1 inline photo upload per request, worst (fragmented) / best: before %u B %.1f / %.1f s; "
                "default %u B %.1f / %.1f s; album turn %u B %.1f / %.1f s",
                (unsigned)before, uploadMs(before, true) / 1000.0, uploadMs(before, false) / 1000.0, (unsigned)def,
                uploadMs(def, true) / 1000.0, uploadMs(def, false) / 1000.0, (unsigned)album, uploadMs(album, true) / 1000.0,
                uploadMs(album, false) / 1000.0);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE(uploadMs(def, true) > uploadMs(before, true));
}

// ---- the request's clock covers the photos' upload (coordinator item 1) --------------------------------------
// The transport's one deadline covers the connect, the body and the answer (src/agent/transport_tls.cpp TlsIo::deadline),
// so a request that carries inline photos gets the read window plus their predicted upload on the device link; a
// request with no photo splice keeps the read window alone (as before), and the window is never cut by a long body.
inline void test_a_long_inline_upload_never_takes_the_answers_time() {
  for (Wire w : {Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral, Wire::Routed}) {
    Chat c(w);
    plain::TurnOutcome out;
    TXB_OK(c.turn("no photo yet", out));
    const uint32_t plainMs = c.b->model.requests().back().req.timeoutMs;
    c.b->advance(60);
    TXB_OK(c.turn("six of 250 KB", out, c.album(6, 250000)));
    const agent::HttpRequest& r = c.b->model.requests().back().req;
    size_t b64 = 0;
    for (int i = 0; i < 6; ++i) b64 += (250000 + 2) / 3 * 4;
    const uint32_t upload = nimbus::orch::roundOverheadMs(nimbus::orch::BudgetLink::Device, b64, true, 0, 0) -
                            nimbus::orch::kBudgetConnectMs;
    char msg[160];
    std::snprintf(msg, sizeof msg, "%s: timeout %u ms with photos, %u ms without, upload %u ms", wireName(w),
                  (unsigned)r.timeoutMs, (unsigned)plainMs, (unsigned)upload);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(r.timeoutMs >= plainMs + upload, msg);
    if (w == Wire::Routed)   // the router is told the answer's part only
      for (const auto& h : r.headers)
        if (h.first == agent::providers::kRoutedDeadlineHeader)
          TEST_ASSERT_TRUE_MESSAGE(std::stoul(h.second) < r.timeoutMs - upload + 1, msg);
  }
}

inline void run() {
  RUN_TEST(test_a_long_inline_upload_never_takes_the_answers_time);
  RUN_TEST(test_the_inline_budget_upload_seconds_are_reported);
  RUN_TEST(test_an_album_never_pushes_an_earlier_photo_out);
  RUN_TEST(test_every_earlier_photo_goes_by_id_up_to_twenty);
  RUN_TEST(test_an_expired_id_is_uploaded_again_from_the_card);
  RUN_TEST(test_no_id_changes_inside_a_warm_window);
  RUN_TEST(test_a_restart_names_the_same_ids);
  RUN_TEST(test_the_cached_prefix_only_grows_on_every_wire);
  RUN_TEST(test_a_refusal_with_photos_is_checked_by_behavior_once);
  RUN_TEST(test_a_404_on_a_file_id_uploads_it_again);
  RUN_TEST(test_a_size_refusal_keeps_the_ids_and_a_400_renews_them);
  RUN_TEST(test_a_photo_with_no_memory_is_its_line_for_one_request_only);
  RUN_TEST(test_every_photo_takes_its_stated_form_and_keeps_it_across_a_restart);
}

}  // namespace photo_budget_tests
