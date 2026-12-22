#pragma once
// Lane E2-PHO2: photo copies at OpenAI beside Anthropic's: every id knows its home, each home has its own places, its own
// waiting deletions and its own wait. Over the product's uploader, delete step, photo-id composition and engine; the fake
// Files API (FilesApi) fails a test when a home is asked with another's key, or for another's id.
#include "../support/scripted_provider/wire_fixture.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/spend_ceiling.h"

namespace photo_budget_tests {

constexpr const char* kPhotoFixtures = "test/support/fixtures/openai_wire_2026-12";
inline std::string fileText(const std::string& path) {
  std::string s;
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    char buf[4096];
    for (size_t got; (got = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, got);
    std::fclose(f);
  }
  TEST_ASSERT_FALSE_MESSAGE(s.empty(), path.c_str());
  return s;
}
inline sp::WireFixture recordedAnswer(const char* name) {
  std::vector<sp::WireFixture> all;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(sp::loadWireFixtures(kPhotoFixtures, all, err), err.c_str());
  for (const sp::WireFixture& f : all)
    if (has(f.file, name)) return f;
  TEST_FAIL_MESSAGE(name);
  return {};
}
inline Wire otherId(Wire w) { return w == Wire::AnthropicId ? Wire::OpenAIId : Wire::AnthropicId; }
inline int homeOf(Wire w) { return w == Wire::OpenAIId; }

// ---- the wire, against what the probe recorded (21 Dec 2026, evidence/openai_03, 04, 31) ---------------------------------
inline void test_an_openai_request_and_upload_are_what_the_probe_recorded() {
  JsonDocument ask, up, sent;
  TEST_ASSERT_FALSE(deserializeJson(ask, fileText(std::string(kPhotoFixtures) + "/photo_by_id_request.json")));
  TEST_ASSERT_FALSE(deserializeJson(up, fileText(std::string(kPhotoFixtures) + "/photo_upload_request.json")));
  Chat c(Opts{Wire::OpenAIId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  TEST_ASSERT_FALSE(deserializeJson(sent, c.last(), DeserializationOption::NestingLimit(64)));
  // The photo's part, byte for byte, but for the id.
  JsonDocument want;
  want.set(ask["input"][0]["content"][0]);
  want["file_id"] = c.ids[refOf(0)];
  std::string part;
  serializeJson(want, part);
  TEST_ASSERT_TRUE_MESSAGE(has(c.last(), part), part.c_str());
  TEST_ASSERT_TRUE(c.b->model.requests().back().req.splices.empty());
  TEST_ASSERT_FALSE(sent["store"] | true);
  // The upload: the same fields in the same order, then the file with its type.
  struct Tap : agent::HttpTransport {
    std::string path, body, auth;
    bool exec(const agent::HttpRequest& r, agent::HttpResponse& o, std::string&) override {
      path = r.path, body = agent::materializeBody(r), auth = FilesApi::headerOf(r, "Authorization");
      o.status = 200, o.body = recordedAnswer("photo_upload.txt").body;
      return true;
    }
  } tap;
  pv::ProviderDeps pd;
  pd.http = &tap;
  pd.key = [](const char*) { return std::string("sk-x"); };
  nimbus::orch::TurnImages set;
  nimbus::orch::TurnImage it;
  const std::string px = jpeg('u', 900);
  it.ref = "0123456789abcdef", it.mime = "image/jpeg", it.bytes = (const uint8_t*)px.data(), it.len = px.size();
  set.items.push_back(it);
  TEST_ASSERT_EQUAL(1, pv::uploadTurnPhotos(pd, set));   // the home is still the chat's: OpenAI
  TEST_ASSERT_EQUAL_STRING(up["path"], tap.path.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer sk-x", tap.auth.c_str());
  TEST_ASSERT_EQUAL_STRING("file-Openai03UploadVision30", set.items[0].fileId.c_str());
  size_t at = 0;
  for (JsonPairConst f : up["form"].as<JsonObjectConst>()) {
    const size_t here = tap.body.find(std::string("name=\"") + f.key().c_str() + "\"\r\n\r\n" + f.value().as<const char*>() + "\r\n");
    TEST_ASSERT_TRUE_MESSAGE(here != std::string::npos && here >= at, f.key().c_str());
    at = here;
  }
  const size_t file = tap.body.find("name=\"file\"; filename=\"0123456789abcdef.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n");
  TEST_ASSERT_TRUE(file != std::string::npos && file > at && has(tap.body, px));
}

// ---- one upload a photo, then its id ------------------------------------------------------------------------------------
// The album's own turn (two rounds), later turns, a restart, a break of 29 days: one upload of each photo, no pixels.
inline void test_openai_photos_are_uploaded_once_and_named_after() {
  Chat c(Opts{Wire::OpenAIId});
  plain::TurnOutcome out;
  TXB_OK(c.turnWith("ten", out, c.album(10), {sp::call("clock_now"), sp::say("ok")}));
  const std::map<std::string, std::string> first = c.ids;
  for (int t = 0; t < 4; ++t) {
    if (t == 1) c.restart();
    if (t == 2) pass(c, 29 * kDay);
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
  }
  TEST_ASSERT_EQUAL(10, c.uploads);
  TEST_ASSERT_TRUE(c.ids == first);
  for (const sp::Recorded& r : c.b->model.requests())
    for (int i = 0; i < 10; ++i) expectForm(c, r.body, i, Form::Id, "every request");
}

// Before the clock is set (a start with no network time yet) the photos go to the home of the head as well, and the first
// turn with a clock leaves one copy of each, there.
inline void test_with_no_clock_the_uploads_go_to_the_heads_own_home() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{otherId(w)});
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(2)));
    c.switchTo(w);
    c.restart();
    const uint64_t epoch = c.b->epoch;
    c.b->epoch = 0;
    TXB_OK(c.turn("no clock yet", out, c.album(1)));
    for (auto& a : c.account)
      if (!a.second.born) a.second.born = epoch;   // the account has a clock of its own
    c.b->epoch = epoch + 60;
    for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Id, wireName(w));
    namesOnlyLiving(c, api, c.b->model.requests().size() - 1, wireName(w));
    TXB_OK(c.turn("and now", out));
    api.drain();
    for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_MESSAGE(1, api.copiesOf(refOf(i), homeOf(w)), wireName(w));
    namesOnlyLiving(c, api, c.b->model.requests().size() - 1, wireName(w));
  }
}

// ---- C5: the same photo sent twice -------------------------------------------------------------------------------------
inline void test_the_same_photo_sent_again_keeps_its_copy_and_its_id() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(2)));
    const std::map<std::string, std::string> first = c.ids;
    const std::string before = c.last();
    c.b->advance(60);
    std::vector<tx::Part> again = {photo_tests::photoPart(refOf(0), 60000)};
    for (const tx::Part& p : c.album(1)) again.push_back(p);   // beside a new one
    TXB_OK(c.turn("the same one, and another", out, again));
    TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)pv::pendingUploadDeletes(), wireName(w));
    for (const auto& f : first) TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "\"" + f.second + "\"") && c.ids[f.first] == f.second, wireName(w));
    expectForm(c, c.last(), 2, Form::Id, "the new one beside it");
  }
}

// ---- two homes at once: every way a copy ends ---------------------------------------------------------------------------
// Three photos with a copy at both homes, the head at `e.wire`. An end of the conversation, or of the photo, ends the copies
// at both; an end of one home's ids leaves the other's alive, and going back uploads nothing.
inline bool endsEverywhere(End e) {
  return e == End::Compaction || e == End::CompactionInATurn || e == End::Clear || e == End::LostAccess || e == End::PhotoDeleted;
}
inline void twoHomes(const EndCase& e) {
  Chat c(Opts{otherId(e.wire)});
  if (e.end == End::Compaction) c.b->compactFirst = false;
  FilesApi api(c);
  plain::TurnOutcome out;
  const uint64_t photoQ = threePhotos(c);
  const std::map<std::string, std::string> away = c.ids;
  c.switchTo(e.wire);
  TXB_OK(c.turn("on the other model", out));
  TEST_ASSERT_EQUAL_MESSAGE(6, c.uploads, e.what);
  const std::map<std::string, std::string> here = c.ids;
  const size_t from = runEnd(c, api, e, photoQ);
  namesOnlyLiving(c, api, from, e.what);
  const bool every = endsEverywhere(e.end);
  for (const auto& f : here) TEST_ASSERT_EQUAL_MESSAGE(deletedByDevice(e) || e.end == End::Refused404, c.account[f.second].deleted, e.what);
  for (const auto& f : away) TEST_ASSERT_EQUAL_MESSAGE(every && deletedByDevice(e), c.account[f.second].deleted, e.what);
  if (every) return;
  const int before = c.uploads;
  const size_t back = c.b->model.requests().size();
  c.switchTo(otherId(e.wire));
  TXB_OK(c.turn("back on the first model", out));
  api.drain();
  TEST_ASSERT_EQUAL_MESSAGE(e.end == End::Expiry ? 3 : 0, c.uploads - before, e.what);
  namesOnlyLiving(c, api, back, e.what);
  for (const auto& f : away) TEST_ASSERT_EQUAL_MESSAGE(e.end != End::Expiry, namedSince(c, back, f.second), e.what);
}
inline void test_every_way_a_copy_ends_with_a_copy_at_both_homes() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (int e = 0; e < (int)End::kCount; ++e)
      for (int r = 0; r < (int)Restart::kCount; ++r) twoHomes(endCase((End)e, (Restart)r, w));
}

// A photo gone from the card ends its copies where a head with a home would name it: on a head with none the message only
// reads its line, and the copies go at the next message on one of the two (at both homes), a summary or a /clear.
inline void test_a_deleted_photo_ends_its_copies_at_the_next_head_with_a_home() {
  for (Wire back : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{Wire::AnthropicId});
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(3)));
    c.switchTo(Wire::OpenAIId);
    TXB_OK(c.turn("there", out));
    c.switchTo(Wire::Mistral);
    deletedFromTheCard(c);
    TXB_OK(c.turn("on a head with no home", out));
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
    c.switchTo(back);
    TXB_OK(c.turn("back", out));
    api.drain();
    for (const auto& a : c.account) TEST_ASSERT_TRUE_MESSAGE(a.second.deleted, wireName(back));
    TEST_ASSERT_EQUAL(6, c.uploads);
  }
}

// The chat moved to a head with no home (Mistral), and the device restarted: a summary stored there ends the copies at both
// homes, from what head.json names; the photos of the turns it keeps stay.
inline void test_a_summary_on_a_head_with_no_home_ends_the_copies_at_both() {
  for (const bool restart : {false, true}) {
    Chat c(Opts{Wire::AnthropicId});
    c.b->compactFirst = false;
    FilesApi api(c);
    plain::TurnOutcome out;
    (void)threePhotos(c);
    c.switchTo(Wire::OpenAIId);
    TXB_OK(c.turn("there", out));
    c.switchTo(Wire::Mistral);
    talk(c, 8);
    TXB_OK(c.turn("a new one, sent as bytes", out, c.album(1)));
    if (restart) c.restart();
    talk(c, 2);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)pv::pendingUploadDeletes(), "a copy ended before the summary");
    compactNow(c);
    TEST_ASSERT_TRUE(coveredThru(c) > 0);
    talk(c, 1);
    api.drain();
    for (const auto& a : c.account) TEST_ASSERT_TRUE_MESSAGE(a.second.deleted, restart ? "after a restart" : "in RAM");
    TEST_ASSERT_EQUAL(6, (int)c.account.size());
  }
}

// ---- C: the places -------------------------------------------------------------------------------------------------------
// 48 photos of one conversation at both homes: nothing is deleted or uploaded again for lack of a place, through switches
// and restarts, and head.json names all 96. A 49th takes a place of its own home only.
inline void test_each_home_has_its_own_places() {
  Chat c(Opts{Wire::AnthropicId});
  FilesApi api(c);
  plain::TurnOutcome out;
  std::map<std::string, std::string> at[2];
  for (int t = 0; t < 6; ++t) TXB_OK(c.turn("eight", out, c.album(8, 200)));
  at[0] = c.ids;
  c.switchTo(Wire::OpenAIId);
  TXB_OK(c.turn("on the other", out));
  TEST_ASSERT_EQUAL(68, c.uploads);   // the newest twenty
  at[1] = c.ids;
  for (int i = 0; i < 48; ++i) {   // the older ones, as if they had been in view there
    if (!ip::heldFileId(c.b->chatKey, refOf(i), c.b->ms).empty()) continue;
    nimbus::orch::TurnImages one;
    nimbus::orch::TurnImage it;
    it.ref = hexOf(i), it.mime = "image/jpeg", it.bytes = (const uint8_t*)c.b->photoStore[refOf(i)].data(), it.len = 200;
    one.items.push_back(it);
    int status = 0;
    TEST_ASSERT_EQUAL(1, c.upload(one, status));
    TEST_ASSERT_TRUE(ip::keepFileId(c.b->chatKey, refOf(i), one.items[0].fileId, c.b->ms, false));
    at[1][refOf(i)] = one.items[0].fileId;
  }
  TEST_ASSERT_EQUAL(96, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  const std::vector<std::string> record = ip::keptIdsRecord(c.b->chatKey, c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(96, (int)record.size());
  tx::HeadState h;
  h.keptIds = record;
  TXB_OK(c.b->log->writeHead(h));   // both lists, inside head.json's limits
  TEST_ASSERT_TRUE(tx::keptIdsOf(c.b->files, c.b->chatKey) == record);
  ip::loseKeptIdsForTest();
  ip::restoreKeptIds(c.b->chatKey, tx::keptIdsOf(c.b->files, c.b->chatKey), c.b->ms, c.b->epoch);
  TEST_ASSERT_EQUAL(96, (int)ip::fileRefCount());
  TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  TXB_OK(c.b->boot());
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    c.switchTo(w);
    TXB_OK(c.turn("one more", out, {}));
    for (const auto& f : at[homeOf(w)]) TEST_ASSERT_EQUAL_STRING_MESSAGE(f.second.c_str(), ip::heldFileId(c.b->chatKey, f.first, c.b->ms).c_str(), wireName(w));
  }
}

// The 49th at a home: hosted keeps 64 places, the device 48; the bound is each home's own.
inline void test_a_full_home_takes_its_own_place_only() {
  for (uint8_t full = 0; full < 2; ++full) {
    ip::loseKeptIdsForTest();
    for (uint8_t home = 0; home < 2; ++home) {
      ip::openIds({home, 77u + home, 300000, 1000, 0});
      for (size_t i = 0; i < ip::kMaxChatFileRefs - (home != full); ++i)
        TEST_ASSERT_TRUE(ip::keepFileId("1001", "p" + std::to_string(i), "id" + std::to_string(home) + "_" + std::to_string(i), 1000 + (uint32_t)i, false));
    }
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
    for (uint8_t home = 0; home < 2; ++home) {
      ip::openIds({home, 77u + home, 300000, 5000, 0});
      TEST_ASSERT_TRUE(ip::keepFileId("2002", "pnew", "new", 5000, false));
      TEST_ASSERT_EQUAL_MESSAGE(home >= full, (int)pv::pendingUploadDeletes(), "a home with a place free, or another's id taken");
      TEST_ASSERT_EQUAL(home == full, ip::heldFileId("1001", "p0", 5000).empty());
    }
  }
  ip::loseKeptIdsForTest();
}

// ---- C: the way back to v6.1.0 -------------------------------------------------------------------------------------------
// v6.1.0's reader, copied from image_parts.cpp at 7cb95c9fe (`recorded`, and restoreKeptIds' rule): what it does with a
// head.json this release wrote. It keeps all of its own ids, names none of OpenAI's and asks for the deletion of none.
namespace v610 {
struct Recorded {
  char ref[40] = {0}, id[96] = {0};
  uint32_t keptAt = 0, keptAgeMs = 0, usedAgeMs = 0;
  bool ours = false;
};
inline bool recorded(const std::string& e, uint64_t epochNow, uint32_t g_account, Recorded& r) {
  unsigned long long kept = 0, used = 0;
  unsigned long mark = 0;
  const int n = epochNow ? std::sscanf(e.c_str(), "%39s %95s %llu %llu %lx", r.ref, r.id, &kept, &used, &mark) : 0;
  if (n < 4 || kept > epochNow || used > epochNow || epochNow - kept >= ip::kKeptIdIdleE2Ms / 1000u) return false;
  r.keptAt = (uint32_t)kept;
  r.keptAgeMs = (uint32_t)(epochNow - kept) * 1000u;
  r.usedAgeMs = (uint32_t)(epochNow - used) * 1000u;
  r.ours = n == 5 && (mark == (g_account ^ ip::kUploadExpiryE2S) || !g_account);
  return true;
}
struct Table {
  std::vector<std::string> held, deleted;
};
inline Table restore(const std::vector<std::string>& record, uint64_t epochNow, uint32_t g_account) {
  Table t;
  for (const std::string& e : record) {
    Recorded r;
    if (!recorded(e, epochNow, g_account, r) || !r.ours) continue;
    (t.held.size() >= 48 ? t.deleted : t.held).push_back(r.id);
  }
  return t;
}
// Its head.json lists: "kept_ids" of at most 48, any list it does not know skipped at up to 64 entries, each up to 128 B.
inline std::vector<std::string> keptIds(const std::string& json) {
  JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, json));
  std::vector<std::string> out;
  for (JsonPairConst k : d.as<JsonObjectConst>()) {
    if (!k.value().is<JsonArrayConst>()) continue;
    const JsonArrayConst list = k.value();
    TEST_ASSERT_TRUE_MESSAGE(list.size() <= (k.key() == "kept_ids" ? 48u : 64u), k.key().c_str());
    for (JsonVariantConst v : list) {
      TEST_ASSERT_TRUE(v.is<const char*>() && std::strlen(v) <= 128);
      if (k.key() == "kept_ids") out.push_back(v.as<const char*>());
    }
  }
  return out;
}
}  // namespace v610
inline void test_v610_reads_its_own_ids_and_none_of_openais() {
  const uint32_t kAnt = 0x1234u, kOai = 0x9876u;
  const uint64_t now = 2000000000ull;
  for (int openai : {0, 1, 20, 48}) {
    ip::loseKeptIdsForTest();
    ip::openIds({1, kOai, 1800000, 700000, now});   // OpenAI's are the most recently used
    for (int i = 0; i < openai; ++i) ip::keepFileId("1001", "p" + std::to_string(i), "file-" + std::to_string(i), 700000, false);
    ip::openIds({0, kAnt, 300000, 700000, now});
    for (int i = 0; i < 48; ++i) ip::keepFileId("1001", "p" + std::to_string(i), "file_" + std::to_string(i), 600000, false);
    txb::MemFiles files;
    tx::TxLog log(files, "1001");
    tx::HeadState h;
    tx::TxArena arena;
    TXB_OK(log.open(h));
    h.keptIds = ip::keptIdsRecord("1001", 700000, now);
    TEST_ASSERT_EQUAL(48 + openai, (int)h.keptIds.size());
    TXB_OK(log.writeHead(h));
    std::string json;
    for (const auto& f : files.files)
      if (has(f.first, "head.json")) json = f.second;
    const v610::Table t = v610::restore(v610::keptIds(json), now + 60, kAnt);
    TEST_ASSERT_EQUAL_MESSAGE(48, (int)t.held.size(), "v6.1.0 lost one of its own");
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)t.deleted.size(), "v6.1.0 deletes a living copy");
    for (const std::string& id : t.held) TEST_ASSERT_EQUAL_MESSAGE(0, (int)id.rfind("file_", 0), "v6.1.0 would name OpenAI's id");
  }
  // Its mark is ours: v6.1.0's formula (plain_engine.cpp restoreIds at 7cb95c9fe).
  const auto fnv1a = [](uint32_t h, const std::string& s) {
    for (unsigned char ch : s) h = (h ^ ch) * 16777619u;
    return h;
  };
  TEST_ASSERT_EQUAL_HEX32(fnv1a(fnv1a(fnv1a(2166136261u, "api.anthropic.com"), "/v1"), "sk-x"), ip::accountOf("api.anthropic.com", "/v1", "sk-x"));
  // The way forward: an entry v6.1.0 wrote (no home) is Anthropic's, named and not uploaded again.
  ip::loseKeptIdsForTest();
  char old[96];
  std::snprintf(old, sizeof old, "pa1 file_old %llu %llu %08lx", (unsigned long long)now - 600, (unsigned long long)now - 60, (unsigned long)(kAnt ^ ip::kUploadExpiryE2S));
  ip::restoreKeptIds("1001", {old}, 700000, now);
  ip::openIds({1, kOai, 1800000, 700000, now});
  TEST_ASSERT_EQUAL_STRING("", ip::heldFileId("1001", "pa1", 700000).c_str());
  ip::openIds({0, kAnt, 300000, 700000, now});
  TEST_ASSERT_EQUAL_STRING("file_old", ip::heldFileId("1001", "pa1", 700000).c_str());
  ip::loseKeptIdsForTest();
}

// ---- B: one home down for an hour ----------------------------------------------------------------------------------------
// A /clear left 48 deletions at one home, which answers 503 for an hour. The other home meanwhile takes an album and
// deletes its own; the poll loop gives the dead one a few passes in the hour; once it answers, every copy goes.
inline void test_one_dead_home_neither_stops_uploads_nor_spins() {
  for (int dead = 0; dead < 2; ++dead) {
    Chat c(Opts{dead ? Wire::OpenAIId : Wire::AnthropicId});
    FilesApi api(c);
    const pv::ProviderDeps pd = api.deps();
    plain::TurnOutcome out;
    TXB_OK(c.turn("open", out));
    for (int i = 0; i < 48; ++i) {
      const std::string id = (dead ? "file-w" : "file_w") + std::to_string(i);
      c.account[id] = Chat::Copy{"pw" + std::to_string(i), c.keyAt(dead), c.b->epoch, false, dead};
      ip::keepFileId("2002", "pw" + std::to_string(i), id, c.b->ms, false);
    }
    c.switchTo(dead ? Wire::AnthropicId : Wire::OpenAIId);
    TEST_ASSERT_EQUAL(48, ip::dropChatFileIds("2002", {}, c.b->ms, c.b->epoch));
    api.down[dead] = 503;
    int busy = 0;
    const auto passes = [&](uint32_t seconds) {
      for (uint32_t s = 0; s < seconds; ++s, c.b->advance(1))
        if (pv::uploadDeleteDue(c.b->ms)) (void)pv::uploadDeleteStep(pd, c.b->ms), ++busy;
    };
    passes(600);
    TXB_OK(c.turn("an album meanwhile", out, c.album(10)));
    TEST_ASSERT_EQUAL_MESSAGE(10, c.uploads, "a dead home stopped the other's uploads");
    for (int i = 0; i < 10; ++i) expectForm(c, c.last(), i, Form::Id, "while the other home is down");
    TEST_ASSERT_EQUAL(10, ip::dropChatFileIds(c.b->chatKey, {}, c.b->ms, c.b->epoch));
    passes(3000);
    char msg[96];
    std::snprintf(msg, sizeof msg, "%d passes, %d asked at the dead home, %d at the other", busy, api.askedAt[dead], api.askedAt[!dead]);
    TEST_ASSERT_EQUAL_MESSAGE(10, api.askedAt[!dead], msg);
    TEST_ASSERT_TRUE_MESSAGE(api.askedAt[dead] >= 3 && api.askedAt[dead] <= 6 && busy == api.askedAt[dead] + 10, msg);
    TEST_ASSERT_EQUAL(48, (int)pv::pendingUploadDeletes());
    api.down[dead] = 0;
    passes(1800 + 48);
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
    for (const auto& a : c.account) TEST_ASSERT_TRUE_MESSAGE(a.second.deleted, a.first.c_str());
  }
}

// The back-pressure is each home's own too: 64 deletions waiting at one, its photos go as bytes in that turn; the other
// uploads. Once they are gone its photos are uploaded with the next message (never taken as refused).
inline void test_a_full_delete_queue_holds_back_its_own_home_for_the_turn_only() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const bool elsewhere : {false, true}) {
      Chat c(Opts{w});
      FilesApi api(c);
      plain::TurnOutcome out;
      TXB_OK(c.turn("open", out));
      for (int i = 0; i < 64; ++i) ip::keepFileId("2002", "pw" + std::to_string(i), "gone" + std::to_string(i), c.b->ms, false);
      TEST_ASSERT_EQUAL(64, ip::dropChatFileIds("2002", {}, c.b->ms, c.b->epoch));
      TXB_OK(c.turnWith("three", out, c.album(3), {sp::call("clock_now"), sp::say("ok")}));
      c.b->advance(60);
      TXB_OK(c.turn("still full", out));
      TEST_ASSERT_EQUAL(0, c.attempts);
      for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "the queue is full");
      if (elsewhere) c.switchTo(otherId(w));
      else api.drain();
      TXB_OK(c.turn("and now", out));
      TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, elsewhere ? "another home's queue held uploads back" : "photos the queue held back were taken as refused");
      for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Id, wireName(c.o.wire));
    }
}

// ---- D: an upload is no model call -----------------------------------------------------------------------------------------
struct SpendSeen {
  static int& reports() { static int n = 0; return n; }
  static void sink(nimbus::orch::SpendSeam, const char*, const nimbus::orch::TurnSpend&, uint64_t) { ++reports(); }
};
struct Refusal {
  int status;
  const char* body;
  bool closes;       // no more uploads there until the key or the provider changes, a restart, or a day
  bool photoOnly;    // this photo alone is not tried again
};
inline const std::vector<Refusal>& refusals() {
  static const std::vector<Refusal> all = {
      {401, R"({"error":{"message":"You have insufficient permissions for this operation.","type":"invalid_request_error","code":null}})", true, false},
      {401, R"({"error":{"message":"Incorrect API key provided","type":"invalid_request_error","code":"invalid_api_key"}})", true, false},
      {403, R"({"type":"error","error":{"type":"permission_error","message":"x"}})", true, false},
      {404, "{}", true, false},
      {405, "{}", true, false},
      {400, R"({"type":"error","error":{"type":"invalid_request_error","message":"x","details":{"error_code":"storage_quota_exceeded"}}})", true, false},
      {402, R"({"error":{"message":"x","type":"insufficient_quota","code":"insufficient_quota"}})", false, true},
      {400, R"({"error":{"message":"storage_quota_exceeded","type":"invalid_request_error","code":null}})", false, true},   // words alone say nothing
      {413, "{}", false, true},
      {429, "{}", false, false},
      {500, "{}", false, false},
      {503, "{}", false, false},
      {-1, "{}", false, false}};
  return all;
}
inline const char* slugOf(Wire w) { return w == Wire::OpenAIId ? "openai" : "anthropic"; }
inline void refusedUploads(Wire w, const Refusal& f) {
  char what[96];
  std::snprintf(what, sizeof what, "%s, upload HTTP %d", wireName(w), f.status);
  auto& park = nimbus::orch::providerPark();
  park.clear();
  Chat c(Opts{w});
  c.failStatus = f.status, c.failBody = f.body;
  plain::TurnOutcome out;
  const int spent = SpendSeen::reports();
  TXB_OK(c.turn("look", out, c.album(3)));
  TEST_ASSERT_TRUE_MESSAGE(out.delivered, what);
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, what);   // in the same turn, as bytes
  TEST_ASSERT_FALSE_MESSAGE(park.isParked(slugOf(w)), what);
  const int firstTurn = c.attempts;
  TEST_ASSERT_EQUAL_MESSAGE(f.closes || f.status < 0 ? 1 : 3, firstTurn, what);
  // The next turns: closed, none is asked for; a photo refused by itself: once more as an earlier one, then never;
  // a busy or absent service: one a turn.
  for (int t = 0; t < 3; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
    for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, what);
  }
  TEST_ASSERT_EQUAL_MESSAGE(f.closes ? 0 : 3, c.attempts - firstTurn, what);
  TEST_ASSERT_FALSE_MESSAGE(park.isParked(slugOf(w)), what);
  TEST_ASSERT_EQUAL_MESSAGE(spent, SpendSeen::reports(), what);
  // Deletions neither.
  c.failStatus = 0;
  ip::keepFileId("9009", "px", "file_x", c.b->ms, false);
  TEST_ASSERT_EQUAL(1, ip::dropChatFileIds("9009", {}, c.b->ms, c.b->epoch));
  FilesApi api(c);
  api.down[homeOf(w)] = f.status < 0 ? 500 : f.status;
  (void)pv::uploadDeleteStep(api.deps(), c.b->ms);
  TEST_ASSERT_FALSE_MESSAGE(park.isParked(slugOf(w)), what);
  TEST_ASSERT_EQUAL_MESSAGE(spent, SpendSeen::reports(), what);
}
inline void test_a_refused_upload_parks_nothing_spends_nothing_and_sends_bytes() {
  nimbus::orch::installSeamMeter(&SpendSeen::sink);
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const Refusal& f : refusals()) refusedUploads(w, f);
  nimbus::orch::installSeamMeter(nullptr);
  nimbus::orch::providerPark().clear();
}
// While a provider is parked and its re-check is due, an upload does not use the re-check up (the chat's own request needs
// it); and with paid calls frozen an upload still goes (it is free).
inline void test_an_upload_takes_no_recheck_and_is_free_under_a_freeze() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    TXB_OK(c.turn("open", out));
    auto& park = nimbus::orch::providerPark();
    park.clear();
    park.park(slugOf(w), nimbus::orch::PaidSeam::Chat, 1u, nimbus::orch::ProviderPark::Refusal{nimbus::orch::ParkKind::Billing, 402, nimbus::orch::ParkCause::Unspecified}, c.b->ms);
    TEST_ASSERT_TRUE(park.isParked(slugOf(w)));
    c.b->ms += kDay * 1000u;   // its re-check is long due
    nimbus::orch::installSpendFreeze([] { return true; });
    nimbus::orch::TurnImages one;
    nimbus::orch::TurnImage it;
    const std::string px = jpeg('u', 900);
    it.ref = hexOf(1), it.mime = "image/jpeg", it.bytes = (const uint8_t*)px.data(), it.len = px.size();
    one.items.push_back(it);
    int status = 0;
    TEST_ASSERT_EQUAL_MESSAGE(1, c.upload(one, status), "a free upload was refused as spend");
    nimbus::orch::installSpendFreeze(nullptr);
    TEST_ASSERT_FALSE_MESSAGE(park.isProbing(slugOf(w)), "an upload took the parked provider's re-check");
    TEST_ASSERT_TRUE(park.claimProbe(slugOf(w), nimbus::orch::PaidSeam::Chat, c.b->ms));
    park.clear();
  }
}

// What a home refused (uploads as a whole, a 403; each photo by itself, a 413) is asked for again with another key there,
// after a restart or a day later. Not after an hour, not for another chat on the same key, and not after a turn on the other
// provider: each home's own memory.
enum class Again : uint8_t { AnHour, AnotherChat, AnotherProvider, AnotherKey, ARestart, ADay, kCount };
inline void waitFor(Chat& c, Again way, Wire w) {
  plain::TurnOutcome out;
  if (way == Again::AnHour) c.b->advance(3600);
  if (way == Again::AnotherKey) c.setKey(FilesApi::workspaceOf(c.b->headKeyText) + "-second");
  if (way == Again::ARestart) c.restart();
  if (way == Again::AnotherChat) {   // it gets the same two photos below
    c.b->chatKey = "2002";
    TXB_OK(c.b->powerCycle());
  }
  if (way == Again::AnotherProvider) {
    c.switchTo(otherId(w));
    TXB_OK(c.turn("elsewhere", out));
    TEST_ASSERT_EQUAL(2, c.uploads);
    c.switchTo(w);
  }
  if (way != Again::ADay) return;
  c.b->advance(80000);
  TXB_OK(c.turn("not yet", out));
  TEST_ASSERT_EQUAL(0, c.uploads);
  c.b->advance(6500);
}
inline void whatAHomeRefused(int refusal) {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (int way = 0; way < (int)Again::kCount; ++way) {
      Chat c(Opts{w});
      plain::TurnOutcome out;
      c.failStatus = refusal;
      const std::vector<tx::Part> two = c.album(2);
      TXB_OK(c.turn("look", out, two));
      TXB_OK(c.turn("again", out));   // (a photo refused in its album is asked for once more by itself)
      TEST_ASSERT_EQUAL(refusal == 403 ? 1 : 4, c.attempts);
      c.failStatus = 0;
      waitFor(c, (Again)way, w);
      const int before = c.uploads;
      TXB_OK(c.turn("and now?", out, way == (int)Again::AnotherChat ? two : std::vector<tx::Part>{}));
      const bool open = way >= (int)Again::AnotherKey || (way == (int)Again::AnotherChat && refusal != 403);
      char what[80];
      std::snprintf(what, sizeof what, "%s, HTTP %d, way %d", wireName(w), refusal, way);
      TEST_ASSERT_EQUAL_MESSAGE(open ? 2 : 0, c.uploads - before, what);
      expectForm(c, c.last(), 0, open ? Form::Id : Form::Pixels, what);
    }
}
inline void test_a_closed_home_opens_again() {
  whatAHomeRefused(403);
  whatAHomeRefused(413);
}

// With uploads closed at a home its turns are inline turns from their open: the newest six as bytes, the rest their line,
// and the view tool shows an older one (its bytes in the request), never "device memory is short now".
inline void bindView(Chat& c) {
  c.b->registryDispatch = true;
  c.b->reg.add("view", "", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
    return nimbus::orch::ToolResult::ok("photo " + refOf(2) + ": shown here");
  });
}
inline sp::Step viewStep() { return sp::call("view", "{\"id\":\"" + refOf(2) + "\"}"); }
inline int imagesIn(const Chat& c, const std::string& body) {
  int n = 0;
  for (int i = 0; i < c.photos; ++i) n += c.image(body, i);
  return n;
}
inline void test_with_uploads_closed_the_turn_is_an_inline_turn() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    bindView(c);
    plain::TurnOutcome out;
    c.failStatus = 403;
    for (int t = 0; t < 6; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("two", out, c.album(2)));
    }
    TEST_ASSERT_EQUAL(1, c.attempts);
    c.b->advance(60);
    TXB_OK(c.turnWith("the third one again?", out, {}, {viewStep(), sp::say("seen")}));
    const std::string& first = c.b->model.requests()[c.b->model.requests().size() - 2].body;
    TEST_ASSERT_EQUAL_MESSAGE(6, imagesIn(c, first), wireName(w));
    for (int i = 0; i < 12; ++i) expectForm(c, first, i, i >= 6 ? Form::Pixels : Form::Line, "closed: the newest six");
    TEST_ASSERT_EQUAL_MESSAGE(7, imagesIn(c, c.last()), wireName(w));
    expectForm(c, c.last(), 2, Form::Pixels, "closed: a view of an older one");
    TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "memory is short"), wireName(w));
    TEST_ASSERT_EQUAL(1, c.attempts);
    std::vector<std::string> open;   // the open's own list, what the device holds copies for
    for (const tx::Item& it : engine_tests::storedOf(*c.b))
      if (it.kind == tx::ItemKind::TurnOpen) open = it.photos;
    TEST_ASSERT_EQUAL_MESSAGE(6, (int)open.size(), wireName(w));
  }
}
// The home takes uploads, but not this photo's (a 413), or none this turn (a 429): past the inline budget its message has only
// its line, and a view of it shows it.
inline void test_a_view_shows_a_photo_whose_upload_was_refused() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const int status : {413, 429}) {
      Chat c(Opts{w});
      bindView(c);
      plain::TurnOutcome out;
      TXB_OK(c.turn("two", out, c.album(2)));
      c.failStatus = status;
      for (int t = 0; t < 5; ++t) {
        c.b->advance(60);
        TXB_OK(c.turn("two", out, c.album(2)));
      }
      c.b->advance(60);
      TXB_OK(c.turnWith("the third one again?", out, {}, {viewStep(), sp::say("seen")}));
      char what[64];
      std::snprintf(what, sizeof what, "%s, upload HTTP %d", wireName(w), status);
      expectForm(c, c.b->model.requests()[c.b->model.requests().size() - 2].body, 2, Form::Line, what);
      expectForm(c, c.last(), 2, Form::Pixels, what);
      expectForm(c, c.last(), 0, Form::Id, what);
      TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "memory is short"), what);
      // Viewed three times in one turn (review K4): the newest view carries it, each other result says where it is or was.
      c.b->advance(60);
      const size_t from = c.b->model.requests().size();
      TXB_OK(c.turnWith("and again?", out, {}, {viewStep(), viewStep(), viewStep(), sp::say("seen")}));
      expectForm(c, c.b->model.requests()[from + 2].body, 2, Form::Pixels, what);
      TEST_ASSERT_TRUE_MESSAGE(has(c.b->model.requests()[from + 2].body, "photo " + refOf(2) + " 1 of 2: attached above"), what);
      for (size_t i = from; i < c.b->model.requests().size(); ++i)
        TEST_ASSERT_FALSE_MESSAGE(has(c.b->model.requests()[i].body, "memory is short"), what);
    }
}
// Review K1: an upload is taken (2xx) and its answer is cut, or names no file: one copy nobody can name, not ten. The turn
// goes on with the photos as bytes; the next one uploads them.
inline void test_an_upload_whose_answer_is_lost_ends_the_turns_uploads() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const char* body : {"", "{\"id\":\"file-01", "{\"object\":\"file\"}", "<html></html>"}) {
      Chat c(Opts{w});
      plain::TurnOutcome out;
      c.failStatus = 200, c.failBody = body;
      TXB_OK(c.turn("ten", out, c.album(10)));
      TEST_ASSERT_EQUAL_MESSAGE(1, c.attempts, body);
      TEST_ASSERT_TRUE(out.delivered);
      for (int i = 0; i < 10; ++i) expectForm(c, c.last(), i, Form::Pixels, body);
      c.failStatus = 0;
      c.b->advance(60);
      TXB_OK(c.turn("and now?", out));
      for (int i = 0; i < 10; ++i) expectForm(c, c.last(), i, Form::Id, body);
    }
}
// Review K3: seventy photos refused by themselves (413). Each is asked for once: the list of them lets the oldest go, so the
// newest are in it, and a turn of three requests uploads none twice.
inline void test_the_newest_refused_photos_are_not_asked_again() {
  Chat c(Opts{Wire::OpenAIId});
  plain::TurnOutcome out;
  c.failStatus = 413;
  for (int t = 0; t < 7; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("ten", out, c.album(10)));
  }
  c.b->advance(60);
  TXB_OK(c.turn("all of them are asked for once more", out));
  c.b->advance(60);
  const int before = c.attempts;
  TXB_OK(c.turnWith("and now?", out, {}, {sp::call("clock_now"), sp::call("clock_now"), sp::say("ok")}));
  TEST_ASSERT_EQUAL_MESSAGE(before, c.attempts, "a refused photo in view went up again");
}

// ---- G, C3: a model the provider does not know -------------------------------------------------------------------------------
inline sp::Step noModel(int home) {
  static const std::string kOpenAi = [] {
    std::vector<sp::WireFixture> all;
    std::string err;
    TEST_ASSERT_TRUE(sp::loadWireFixtures("test/support/fixtures/openai_wire_2026-11", all, err));
    for (const auto& f : all)
      if (has(f.file, "error_model_not_found")) return f.body;
    return std::string();
  }();
  return sp::httpError(404, home ? kOpenAi : errBody("not_found_error", "model: gone"));
}
// Twenty photos by id and a model that is gone: OpenAI's typed code is the model's at once, no upload ever; Anthropic's 404
// does not say which, so the first message uploads them once more, and no later one does. The ids stay living and named
// once the model answers again.
inline void test_a_gone_model_never_uploads_the_photos_at_every_message() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    const int home = homeOf(w);
    Chat c(Opts{w});
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("ten", out, c.album(10)));
    c.b->advance(60);
    TXB_OK(c.turn("ten more", out, c.album(10)));
    for (int m = 0; m < 4; ++m) {
      c.b->advance(60);
      const size_t before = c.b->model.requests().size();
      std::vector<sp::Step> steps = {noModel(home)};
      if (!home) steps.push_back(noModel(home));
      if (m == 2) TXB_OK(c.b->powerCycle());   // another chat was served meanwhile: the binding is new, the answer the same
      (void)c.turnWith("message " + std::to_string(m), out, {}, steps);
      TEST_ASSERT_TRUE_MESSAGE(out.modelUnusable, wireName(w));
      TEST_ASSERT_EQUAL_MESSAGE(home ? 1 : 2, (int)(c.b->model.requests().size() - before), wireName(w));
      TEST_ASSERT_EQUAL_MESSAGE(home ? 20 : 40, c.uploads, wireName(w));
    }
    api.drain();
    c.b->advance(60);
    const int uploads = c.uploads;
    TXB_OK(c.turn("the model is back", out));
    TEST_ASSERT_TRUE(out.delivered);
    TEST_ASSERT_EQUAL_MESSAGE(uploads, c.uploads, wireName(w));
    for (int i = 0; i < 20; ++i) expectForm(c, c.last(), i, Form::Id, "the model is back");
    namesOnlyLiving(c, api, c.b->model.requests().size() - 1, wireName(w));
  }
}
// The same with a second provider to answer: it sees every photo as bytes at every message, the one just sent included (they
// went as lines for the gone head's sake only), and nothing is uploaded again; also when its own model is gone too and a
// third answers (that never takes the first head's place in memory).
inline plain::FailoverTarget standIn(Wire w, bool routed = false) {
  txb::Row row;
  TEST_ASSERT_TRUE(rowOf(slotOfWire(w), routed, row));
  plain::FailoverTarget t;
  t.provider = routed ? "cumulo" : caps::slotName(row.slot);
  t.host = t.head.host = row.host;
  t.model = txb::turnModel(row);
  t.dialect = row.dialect;
  t.head.routed = routed;
  t.head.key = [] { return std::string("sk-fallback"); };
  t.cost.inMicroPerM = t.cost.outMicroPerM = 1000000;
  t.seesPhotos = true;
  return t;
}
inline void test_the_stand_in_of_a_gone_model_sees_every_photo() {
  for (const bool secondGone : {false, true}) {
    Chat c(Opts{Wire::AnthropicId});
    plain::TurnOutcome out;
    TXB_OK(c.turn("three", out, c.album(3)));
    c.b->failover = [](const plain::FailoverAsk&, std::vector<plain::FailoverTarget>& to) {
      to.push_back(standIn(Wire::OpenAI));
      to.push_back(standIn(Wire::Mistral));
    };
    TXB_OK(c.b->powerCycle());
    for (int m = 0; m < 3; ++m) {
      c.b->advance(60);
      std::vector<sp::Step> steps = {noModel(0), noModel(0)};
      if (secondGone) steps.push_back(noModel(1));
      steps.push_back(sp::say("the stand-in"));
      TXB_OK(c.turnWith("a new one " + std::to_string(m), out, c.album(1), steps));
      TEST_ASSERT_TRUE(out.delivered);
      TEST_ASSERT_EQUAL_STRING(secondGone ? "api.mistral.ai" : "api.openai.com", c.b->model.requests().back().req.host.c_str());
      for (int i = 0; i < c.photos; ++i) expectForm(c, c.last(), i, Form::Pixels, secondGone ? "the third head" : "the stand-in");
      static const int kUploads[] = {7, 9, 10};   // the new one, and once the three before it; the first new one's own copy; the newest
      TEST_ASSERT_EQUAL_MESSAGE(kUploads[m], c.uploads, "the photos were uploaded again for a gone model");
    }
  }
}
// The head that was gone answers again while its ids were lost: the photos go as their lines in that message, the ids are
// forgotten, and the next message has them back by id.
inline void test_lost_ids_on_a_head_that_was_gone_are_found_out() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("two", out, c.album(2)));
  c.b->advance(60);
  (void)c.turnWith("gone", out, {}, {noModel(0), noModel(0)});
  for (auto& a : c.account) a.second.deleted = true;
  c.b->advance(60);
  TXB_OK(c.turnWith("back, the files are not", out, c.album(1), {noModel(0), sp::say("ok")}));   // with a new photo
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_FALSE(out.modelUnusable);
  expectForm(c, c.last(), 0, Form::Line, "asked without the ids");
  TEST_ASSERT_EQUAL(5, c.uploads);
  c.b->advance(60);
  TXB_OK(c.turn("and now", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Id, "uploaded again");   // the new one was never taken as refused
  TEST_ASSERT_EQUAL(8, c.uploads);
  FilesApi api(c);
  namesOnlyLiving(c, api, c.b->model.requests().size() - 1, "after the ids were found lost");
}

// ---- F: how long the cache lives ----------------------------------------------------------------------------------------------
// 25 photos in view. A pause of 10 or 29 minutes changes no photo's form and no byte ahead of the closed turns at OpenAI,
// whatever lifetime the owner chose for Anthropic; past 30 minutes the set is trimmed. At Anthropic 10 minutes are past 5.
inline void test_openais_cache_is_warm_for_half_an_hour() {
  struct Pause { Wire wire; uint16_t cacheMin; uint32_t gap; bool warm; };
  for (const Pause& p : {Pause{Wire::OpenAIId, 5, 600, true}, Pause{Wire::OpenAIId, 5, 1740, true}, Pause{Wire::OpenAIId, 5, 1920, false},
                         Pause{Wire::OpenAIId, 60, 1740, true}, Pause{Wire::OpenAIId, 60, 1920, false},
                         Pause{Wire::AnthropicId, 5, 600, false}, Pause{Wire::AnthropicId, 60, 1920, true}}) {
    Chat c(Opts{p.wire, tx::kPhotosInViewDefault, p.cacheMin});
    plain::TurnOutcome out;
    for (int t = 0; t < 5; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("five", out, c.album(5)));
    }
    const std::string before = c.last();
    c.b->advance(p.gap);
    TXB_OK(c.turn("then", out));
    int ids = 0;
    for (int i = 0; i < 25; ++i) ids += c.formIn(c.last(), i) == Form::Id;
    char what[80];
    std::snprintf(what, sizeof what, "%s, lifetime %d, a pause of %u s", wireName(p.wire), p.cacheMin, (unsigned)p.gap);
    TEST_ASSERT_EQUAL_MESSAGE(p.warm ? 25 : 20, ids, what);
    TEST_ASSERT_EQUAL_MESSAGE(25, c.uploads, what);
    if (p.warm) checkPrefix(before, "five", c.last(), what);
  }
}
// An id is renewed at a cold open only: 29 minutes after the last use it is not, though it would pass its age inside the
// next half hour; 31 minutes after, it is.
inline void test_an_openai_id_is_not_renewed_inside_the_half_hour() {
  for (const bool warm : {true, false}) {
    Chat c(Opts{Wire::OpenAIId});
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(1)));
    c.b->advance(ip::kUploadExpiryE2S - 20 * 60 - 1500 - 1740);
    TXB_OK(c.turn("near its age", out));
    TEST_ASSERT_EQUAL(1, c.uploads);
    c.b->advance(warm ? 1740 : 1920);
    TXB_OK(c.turn("again", out));
    TEST_ASSERT_EQUAL_MESSAGE(warm ? 1 : 2, c.uploads, warm ? "renewed while warm" : "not renewed at a cold open");
  }
}

// Warm at one home says nothing of the other: an id there that would pass its age inside the next window is renewed at the
// turn that comes back to it, though the chat used the first home's a minute ago.
inline void test_an_id_is_renewed_by_its_own_homes_last_use() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(1)));
    c.switchTo(otherId(w));
    c.b->advance(ip::kUploadExpiryE2S - 20 * 60 - 200);   // 200 s under the age it is let go at
    TXB_OK(c.turn("elsewhere", out));
    TEST_ASSERT_EQUAL(2, c.uploads);
    c.switchTo(w);
    c.b->advance(60);
    TXB_OK(c.turn("back", out));
    TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, wireName(w));
  }
}

// ---- H: a change of provider ----------------------------------------------------------------------------------------------------
// Thirty photos in view while warm; the head changes inside the cache life. The first message uploads the newest twenty to
// the new home and no more; the next one, and the way back, upload nothing.
inline void test_a_change_of_provider_uploads_twenty_once() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    for (int t = 0; t < 6; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("five", out, c.album(5)));
    }
    c.b->advance(60);
    TXB_OK(c.turn("all of them", out));
    for (int i = 0; i < 30; ++i) expectForm(c, c.last(), i, Form::Id, "thirty while warm");
    const auto count = [&](const char* text) {
      const int before = c.uploads;
      c.b->advance(60);
      TXB_OK(c.turn(text, out));
      return c.uploads - before;
    };
    c.switchTo(otherId(w));
    TEST_ASSERT_EQUAL_MESSAGE(20, count("the first on the other"), wireName(w));
    for (int i = 0; i < 30; ++i) expectForm(c, c.last(), i, i >= 10 ? Form::Id : Form::Line, "the newest twenty");
    TEST_ASSERT_EQUAL_MESSAGE(0, count("the second"), wireName(w));
    c.switchTo(w);
    TEST_ASSERT_EQUAL_MESSAGE(0, count("back"), wireName(w));
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  }
}
// Another model of the same provider keeps the copies (its cache is cold, the account the same).
inline void test_another_model_of_the_same_provider_keeps_the_copies() {
  Chat c(Opts{Wire::OpenAIId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  c.b->modelOverride = "gpt-6-luna";
  TXB_OK(c.b->powerCycle());
  TXB_OK(c.turn("on a smaller one", out));
  TEST_ASSERT_EQUAL(3, c.uploads);
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Id, "another model");
}

// ---- a fall-back in the middle of a turn --------------------------------------------------------------------------------------------
inline void test_a_fall_back_inside_a_turn_names_no_id_and_keeps_them() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(3)));
    // The fall-back's home has copies of them as well: they are not named by a fall-back either.
    c.switchTo(otherId(w));
    TXB_OK(c.turn("there", out));
    c.switchTo(w);
    c.b->advance(60);
    TXB_OK(c.turn("and here", out));
    TEST_ASSERT_EQUAL(6, c.uploads);
    c.b->failover = [w](const plain::FailoverAsk&, std::vector<plain::FailoverTarget>& to) { to.push_back(standIn(otherId(w))); };
    TXB_OK(c.b->powerCycle());
    c.b->advance(60);
    const size_t from = c.b->model.requests().size();
    TXB_OK(c.turnWith("a tool, then a failure", out, c.album(1),
                      {sp::call("clock_now"), sp::httpError(500), sp::httpError(500), sp::httpError(500), sp::say("the other answered")}));
    TEST_ASSERT_TRUE_MESSAGE(out.delivered, wireName(w));
    TEST_ASSERT_EQUAL(from + 5, c.b->model.requests().size());
    for (int i = 0; i < 4; ++i) expectForm(c, c.last(), i, Form::Pixels, "on the fall-back");
    c.b->failover = nullptr;
    c.b->advance(60);
    TXB_OK(c.turn("the turn after", out));
    TEST_ASSERT_EQUAL_MESSAGE(7, c.uploads, wireName(w));
    for (int i = 0; i < 4; ++i) expectForm(c, c.last(), i, Form::Id, "the turn after");
    namesOnlyLiving(c, api, 0, wireName(w));
    TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  }
}

// ---- a restart inside the turn that uploaded --------------------------------------------------------------------------------------------
// The power goes while the first tool runs: the copies are in head.json since the first answer, so the resumed turn names
// them and none is left behind.
// (On the device the boot that resumes it runs inside a photo turn: test_spend_seams pins that.)
inline void test_a_resumed_turn_names_the_copies_it_has() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    for (int t = 0; t < 3; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("five", out, c.album(5)));
    }
    c.b->advance(60);
    c.b->killAtDispatch = (long)c.b->dispatches;
    (void)c.turnWith("three more", out, c.album(3), {sp::call("clock_now"), sp::say("resumed")});
    TEST_ASSERT_TRUE_MESSAGE(c.b->killed, "the cut came where the case says");
    ip::loseKeptIdsForTest();
    c.maxHeld = 0, c.heldRefs.clear();
    const size_t from = c.b->model.requests().size();
    TXB_OK(c.b->restartAfterCut());
    TEST_ASSERT_EQUAL_MESSAGE(from + 1, c.b->model.requests().size(), "the boot resumed the turn");
    for (int i = 0; i < 18; ++i) expectForm(c, c.last(), i, Form::Id, "the resumed turn");
    TEST_ASSERT_EQUAL_MESSAGE(18, c.uploads, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(0, c.maxHeld, "a copy was read from the card for a photo with an id");
    TEST_ASSERT_FALSE(c.turnIds.on());
  }
}
// Review K2: the power was cut, so the clock is not set when the boot resumes the turn. The ids of head.json cannot be judged
// yet: nothing is uploaded, the newest photos go as bytes, and the first turn with a clock names every copy again.
inline void test_a_resumed_turn_with_no_clock_uploads_nothing() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    FilesApi api(c);
    plain::TurnOutcome out;
    for (int t = 0; t < 5; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("five", out, c.album(5)));
    }
    c.b->advance(60);
    c.b->killAtDispatch = (long)c.b->dispatches;
    (void)c.turnWith("a tool", out, {}, {sp::call("clock_now"), sp::say("resumed")});
    TEST_ASSERT_TRUE_MESSAGE(c.b->killed, "the cut came where the case says");
    ip::loseKeptIdsForTest();
    const uint64_t epoch = c.b->epoch;
    const size_t from = c.b->model.requests().size();
    c.b->epoch = 0;
    TXB_OK(c.b->restartAfterCut());
    TEST_ASSERT_EQUAL_MESSAGE(from + 1, c.b->model.requests().size(), "the boot resumed the turn");
    TEST_ASSERT_EQUAL_MESSAGE(25, c.uploads, wireName(w));
    TEST_ASSERT_EQUAL(6, imagesIn(c, c.last()));
    for (int i = 20; i < 25; ++i) expectForm(c, c.last(), i, Form::Pixels, "the newest album");
    c.b->epoch = epoch + 60;
    TXB_OK(c.turn("and now?", out));
    TEST_ASSERT_EQUAL_MESSAGE(25, c.uploads, "a copy was made twice");
    for (int i = 5; i < 25; ++i) expectForm(c, c.last(), i, Form::Id, "the first turn with a clock");
    for (int i = 0; i < 25; ++i) TEST_ASSERT_EQUAL(1, api.copiesOf(refOf(i)));
  }
}
inline void test_a_restart_inside_a_turn_loses_no_copy_it_made() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("first", out));
    c.b->killAtDispatch = (long)c.b->dispatches;
    (void)c.turnWith("three", out, c.album(3), {sp::call("clock_now"), sp::say("resumed"), sp::say("ok")});
    TEST_ASSERT_TRUE_MESSAGE(c.b->killed, "the cut came where the case says");
    TEST_ASSERT_EQUAL(3, c.uploads);
    ip::loseKeptIdsForTest();
    TXB_OK(c.b->restartAfterCut());
    TXB_OK(c.turn("and now?", out));
    TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, "a copy the turn made was forgotten");
    for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL(1, api.copiesOf(refOf(i)));
  }
}

// ---- the objects taken off the stack, with no memory for them -----------------------------------------------------------------------------
// The turn a restart cut: there is no memory to run it, so the person hears of the cut and the turn is closed; the chat
// is open and answers the next message with the cut one in view. Nothing is lost and nothing runs twice.
inline void test_a_resume_with_no_memory_tells_the_person() {
  Chat c(Opts{Wire::OpenAIId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("first", out));
  c.b->advance(60);
  c.b->killAtDispatch = (long)c.b->dispatches;
  (void)c.turnWith("the cut one", out, c.album(1), {sp::call("clock_now"), sp::say("resumed"), sp::say("ok")});
  TEST_ASSERT_TRUE_MESSAGE(c.b->killed, "the cut came where the case says");
  const size_t from = c.b->model.requests().size(), told = c.b->sent.size();
  {
    engine_tests::alloc_hook::RefuseNothrow none(1000, 100000);
    TXB_OK(c.b->restartAfterCut());
    TEST_ASSERT_EQUAL_MESSAGE(1, engine_tests::alloc_hook::nothrowRefused, "the resume asked for its memory once");
  }
  TEST_ASSERT_EQUAL_MESSAGE(from, c.b->model.requests().size(), "no turn ran");
  TEST_ASSERT_EQUAL_MESSAGE(told + 1, c.b->sent.size(), "the person hears one line");
  TEST_ASSERT_TRUE_MESSAGE(has(c.b->sent.back().text, "restarted"), c.b->sent.back().text.c_str());
  TXB_OK(c.b->restartAfterCut());
  TEST_ASSERT_EQUAL_MESSAGE(told + 1, c.b->sent.size(), "a second boot says it again");
  TXB_OK(c.turn("and now?", out));
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "the cut one"), "the cut message is in the conversation");
}
// An upload and a deletion: as with no answer from the provider. The photo goes with its message as bytes and is uploaded
// at a later turn; the deletion stays queued.
inline void test_a_file_call_with_no_memory_waits() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(Opts{w});
    FilesApi api(c);
    plain::TurnOutcome out;
    {
      engine_tests::alloc_hook::RefuseNothrow none(sizeof(agent::HttpRequest), sizeof(agent::HttpRequest));
      TXB_OK(c.turn("look", out, c.album(1)));
      TEST_ASSERT_TRUE_MESSAGE(engine_tests::alloc_hook::nothrowRefused > 0, "the upload asked for its memory");
    }
    TEST_ASSERT_TRUE(out.delivered);
    TEST_ASSERT_EQUAL(0, c.uploads);
    expectForm(c, c.last(), 0, Form::Pixels, "the turn with no memory for the upload");
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
    expectForm(c, c.last(), 0, Form::Id, "the next turn");
    (void)pv::dropChatPhotoCopies(c.b->chatKey, {}, c.b->ms, c.b->epoch);
    TEST_ASSERT_EQUAL(1, (int)pv::pendingUploadDeletes());
    const pv::ProviderDeps pd = api.deps();
    {
      engine_tests::alloc_hook::RefuseNothrow none(sizeof(agent::HttpRequest), sizeof(agent::HttpRequest));
      TEST_ASSERT_FALSE(pv::uploadDeleteStep(pd, c.b->ms));
    }
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)pv::pendingUploadDeletes(), "a deletion was lost");
    api.drain();
    TEST_ASSERT_EQUAL(0, api.copiesOf(refOf(0)));
  }
}

// ---- any history -----------------------------------------------------------------------------------------------------------------------------
// Random runs over both homes and an inline head: albums, pauses, restarts, new bindings, changed keys, refused uploads,
// deleted photos. In every request each id lives at the home the request goes to; at the end a /clear leaves no copy at any
// home whose key can still delete it.
struct Walk {
  uint32_t seed, s;
  Chat c;
  FilesApi api;
  int named[2] = {0, 0}, switches = 0;
  explicit Walk(uint32_t n) : seed(n), s(n * 2654435761u), c(Opts{n % 2 ? Wire::AnthropicId : Wire::OpenAIId}), api(c) {
    c.b->compactFirst = false;
  }
  uint32_t rnd(uint32_t n) { return s = s * 1664525u + 1013904223u, (s >> 10) % n; }
  // What happens before a turn.
  void event(int t) {
    static const Wire kHeads[] = {Wire::AnthropicId, Wire::OpenAIId, Wire::Mistral};
    static const int kFails[] = {429, 500, 413, 403};
    const uint32_t e = rnd(12);
    if (e < 3) c.switchTo(kHeads[e]), ++switches;
    if (e == 3) api.drain(), c.restart();   // (one with deletions waiting leaves those copies to their 30 days)
    if (e == 4) TXB_OK(c.b->powerCycle());
    if (e == 5 && idWire(c.o.wire)) c.setKey(FilesApi::workspaceOf(c.b->headKeyText) + "-" + std::to_string(t));
    c.failStatus = e == 6 ? kFails[rnd(4)] : 0;
    if (e == 7 && c.photos) goesFromTheCard((int)rnd((uint32_t)c.photos));
    if (e == 8) pass(c, 3 * kDay);
  }
  void goesFromTheCard(int i) { c.b->photoStore.erase(refOf(i)), c.deletedHere.insert(refOf(i)); }
  void turn(int t) {
    c.b->advance(30 + rnd(900));
    event(t);
    const size_t from = c.b->model.requests().size();
    plain::TurnOutcome out;
    TXB_OK(c.turn("turn " + std::to_string(t), out, c.album((int)std::min(rnd(4), 40u - (uint32_t)std::min(c.photos, 40)))));
    char what[64];
    std::snprintf(what, sizeof what, "seed %u turn %d on %s", (unsigned)seed, t, wireName(c.o.wire));
    namesOnlyLiving(c, api, from, what);
    named[c.homeNow()] += idWire(c.o.wire) && has(c.last(), "\"file_id\"");
    if (rnd(3) == 0 || pv::pendingUploadDeletes() > 16) api.drain();   // (a home's queue holds 64: past it the oldest is left)
    for (const auto& p : c.ids)
      for (int home = 0; home < 2; ++home)
        TEST_ASSERT_TRUE_MESSAGE(api.copiesOf(p.first, home) <= 1 + (int)pv::pendingUploadDeletes(), what);
  }
  void cleared() {
    c.failStatus = 0;
    api.drain();
    (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch});
    api.drain();
    for (const auto& a : c.account) {
      char what[120];
      std::snprintf(what, sizeof what, "seed %u: %s, uploaded with %s, outlived its conversation", (unsigned)seed, a.first.c_str(), a.second.key.c_str());
      TEST_ASSERT_FALSE_MESSAGE(api.lives(a.first), what);
    }
  }
};
inline void test_no_history_names_an_id_away_from_its_home() {
  int named[2] = {0, 0}, switches = 0;
  for (uint32_t seed = 1; seed <= 24; ++seed) {
    Walk w(seed);
    for (int t = 0; t < 40; ++t) w.turn(t);
    w.cleared();
    named[0] += w.named[0], named[1] += w.named[1], switches += w.switches;
  }
  TEST_ASSERT_TRUE(named[0] > 150 && named[1] > 150 && switches > 100);
}

inline void run8() {
  RUN_TEST(test_an_openai_request_and_upload_are_what_the_probe_recorded);
  RUN_TEST(test_openai_photos_are_uploaded_once_and_named_after);
  RUN_TEST(test_with_no_clock_the_uploads_go_to_the_heads_own_home);
  RUN_TEST(test_the_same_photo_sent_again_keeps_its_copy_and_its_id);
  RUN_TEST(test_every_way_a_copy_ends_with_a_copy_at_both_homes);
  RUN_TEST(test_a_deleted_photo_ends_its_copies_at_the_next_head_with_a_home);
  RUN_TEST(test_a_summary_on_a_head_with_no_home_ends_the_copies_at_both);
  RUN_TEST(test_each_home_has_its_own_places);
  RUN_TEST(test_a_full_home_takes_its_own_place_only);
  RUN_TEST(test_v610_reads_its_own_ids_and_none_of_openais);
  RUN_TEST(test_one_dead_home_neither_stops_uploads_nor_spins);
  RUN_TEST(test_a_full_delete_queue_holds_back_its_own_home_for_the_turn_only);
  RUN_TEST(test_a_refused_upload_parks_nothing_spends_nothing_and_sends_bytes);
  RUN_TEST(test_an_upload_takes_no_recheck_and_is_free_under_a_freeze);
  RUN_TEST(test_a_closed_home_opens_again);
  RUN_TEST(test_with_uploads_closed_the_turn_is_an_inline_turn);
  RUN_TEST(test_a_view_shows_a_photo_whose_upload_was_refused);
  RUN_TEST(test_an_upload_whose_answer_is_lost_ends_the_turns_uploads);
  RUN_TEST(test_the_newest_refused_photos_are_not_asked_again);
  RUN_TEST(test_a_gone_model_never_uploads_the_photos_at_every_message);
  RUN_TEST(test_the_stand_in_of_a_gone_model_sees_every_photo);
  RUN_TEST(test_lost_ids_on_a_head_that_was_gone_are_found_out);
  RUN_TEST(test_openais_cache_is_warm_for_half_an_hour);
  RUN_TEST(test_an_openai_id_is_not_renewed_inside_the_half_hour);
  RUN_TEST(test_an_id_is_renewed_by_its_own_homes_last_use);
  RUN_TEST(test_a_change_of_provider_uploads_twenty_once);
  RUN_TEST(test_another_model_of_the_same_provider_keeps_the_copies);
  RUN_TEST(test_a_fall_back_inside_a_turn_names_no_id_and_keeps_them);
  RUN_TEST(test_a_restart_inside_a_turn_loses_no_copy_it_made);
  RUN_TEST(test_a_resumed_turn_names_the_copies_it_has);
  RUN_TEST(test_a_resumed_turn_with_no_clock_uploads_nothing);
  RUN_TEST(test_a_resume_with_no_memory_tells_the_person);
  RUN_TEST(test_a_file_call_with_no_memory_waits);
  RUN_TEST(test_no_history_names_an_id_away_from_its_home);
}

}  // namespace photo_budget_tests
