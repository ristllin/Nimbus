#pragma once
#include <sys/stat.h>
#include <unistd.h>

// Lane E2-FIX610, part seven (the owner's rule: a photo's copy is kept until the photo leaves the conversation, at most 30
// days): every way a copy can end, each with no restart, a restart before it, one right after it (the queue of deletions
// is lost), one once its deletions are done, and with the chat's binding built anew (another chat was served). The fake
// account knows every upload, its workspace and its age; deletions go through the product's delete step. The rules, in
// every case: a request names only ids the key in use can read (one 404 where only the account can know: files deleted
// there, or another chat's turn that took the place and then a restart); a photo is never uploaded while a copy of it still
// lives (one that the restart kept from being deleted excepted); a copy that ended is deleted, or goes at the expiry its
// own upload set.
namespace photo_budget_tests {

enum class End : uint8_t { Compaction, CompactionInATurn, Clear, LostAccess, PhotoDeleted, TableFull, Refused404, KeyChanged, OtherWorkspace, Expiry, kCount };
inline const char* endName(End e) {
  static const char* const kNames[] = {"a compaction", "a compaction at a turn's open", "/clear", "lost access", "the photo deleted",
                                       "the table full", "a 404", "another key", "another workspace's key", "the expiry"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == (size_t)End::kCount, "an end with no name");
  return kNames[(int)e];
}
// Rebuilt: no restart, but another chat was served meanwhile, so the chat's binding is built anew and reads head.json.
enum class Restart : uint8_t { None, Before, After, AfterDeleted, Rebuilt, kCount };

inline uint64_t coveredThru(const Chat& c) {
  uint64_t thru = 0;
  for (const tx::Item& it : engine_tests::storedOf(*c.b))
    if (it.kind == tx::ItemKind::Digest) thru = std::max(thru, it.thru);
  return thru;
}
// The owner's /compact: the driver's manual run from the idle step.
inline void compactNow(Chat& c) {
  TEST_ASSERT_TRUE(c.b->idleDriver->requestManual());
  for (int i = 0; i < 6 && c.b->idleDriver->manualPending(); ++i) {
    plain::IdleOutcome o;
    TXB_OK(c.b->idle(o));
  }
}
inline void talk(Chat& c, int turns, size_t bytes = 40) {
  plain::TurnOutcome out;
  for (int i = 0; i < turns; ++i) {
    c.b->advance(120);
    TXB_OK(c.turn("turn " + std::to_string(i) + " " + std::string(bytes, 'q'), out));
  }
}
// Long turns until the engine compacts at a turn's open past the photos (the head's due mark, as photo_tests.h does it).
inline void talkUntilCompacted(Chat& c, uint64_t past) {
  tx::HeadBudget hb;
  TEST_ASSERT_TRUE(tx::budgetFor(c.b->headKey(), tx::Profile::Full, hb).ok());
  plain::TurnOutcome out;
  for (int k = 0; k < 120 && coveredThru(c) < past; ++k) {
    c.b->advance(300);
    sp::Step s = sp::say("reply " + std::string(3000, 'r'));
    s.usage.input = 100;
    s.usage.cacheRead = k % 10 == 9 ? hb.tokens.due : 1000;
    TXB_OK(c.turnWith("turn " + std::string(1500, 'q'), out, {}, {s}));
  }
  TEST_ASSERT_TRUE_MESSAGE(coveredThru(c) >= past, "no compaction passed the photos");
}

struct EndCase {
  End end;
  Restart restart;
  char what[128];
  Wire wire = Wire::AnthropicId;
  bool copiesAfter = false;   // E2-PHO3: photos go as bytes and each reply is followed by their copies; else copies first
};
// The files of the home the head is at, deleted by the owner in his account; the photos, deleted from the card.
inline void deletedInTheAccount(Chat& c) {
  for (auto& a : c.account)
    if (a.second.home == c.homeNow()) a.second.deleted = true;
}
inline void deletedFromTheCard(Chat& c) {
  for (int i = 0; i < 3; ++i) c.b->photoStore.erase(refOf(i)), c.deletedHere.insert(refOf(i));
}
// The copies end. True: the chat's own next turn is what ends them (nothing before it knows).
inline bool endCopies(Chat& c, const EndCase& e, uint64_t lastPhotoQ) {
  switch (e.end) {
    case End::Compaction: compactNow(c); break;
    case End::CompactionInATurn: talkUntilCompacted(c, lastPhotoQ); break;
    case End::Clear: (void)plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch}); break;
    case End::LostAccess:
      (void)plain::endRemovedPhotoCopies(c.b->files, {c.b->chatKey}, [](const std::string&) { return true; }, {c.b->ms, c.b->epoch});
      break;
    case End::PhotoDeleted: deletedFromTheCard(c); return true;
    case End::TableFull:   // a turn of another chat names more photos than the table has places left
      ip::setPhotoTurn(true);
      for (size_t i = 0; i < ip::kMaxChatFileRefs; ++i)
        ip::keepFileId("2002", "pb" + std::to_string(i), "file_other_" + std::to_string(i), c.b->ms);
      ip::setPhotoTurn(false);
      break;
    case End::Refused404: deletedInTheAccount(c); return true;
    case End::KeyChanged: c.setKey(FilesApi::workspaceOf(c.b->headKeyText) + "-second"); return true;
    case End::OtherWorkspace: c.setKey("sk-elsewhere-first"); return true;
    case End::Expiry: pass(c, 30 * kDay); break;
    case End::kCount: break;
  }
  return false;
}
// Whether the device deletes the ended copies: not across a restart that lost its queue, except where the first turn after
// it looks again (a compaction: head.json still named them); a changed key deletes what its workspace holds, also when a
// restart came between (E2-PHO2: head.json says which home an entry is at); the rest are gone.
inline bool undone(const EndCase& e);
inline bool deletedByDevice(const EndCase& e) {
  if (undone(e)) return false;
  if (e.end == End::Refused404 || e.end == End::OtherWorkspace || e.end == End::Expiry) return false;
  return e.restart != Restart::After || e.end == End::Compaction;
}
// The restart undid the end: the place was taken in RAM only, the copies live, and head.json still names them.
// E2-PHO4: and another key of the same Cumulo account ends nothing: the numbers are the account's.
inline bool undone(const EndCase& e) {
  return (e.end == End::TableFull && e.restart == Restart::After) || (e.end == End::KeyChanged && cumuloWire(e.wire));
}
// The next request is answered 404: only the account knows that the copies are gone.
inline bool refusedOnce(const EndCase& e) {
  if (e.end == End::OtherWorkspace && cumuloWire(e.wire)) return true;   // only the router knows whose number it is
  return e.end == End::Refused404 || (e.end == End::TableFull && e.restart == Restart::AfterDeleted);
}
inline bool overForTheChat(End e) { return e == End::Clear || e == End::LostAccess; }

inline void powerCut(Chat& c) { c.restart(), c.b->ms = 5000; }
// A lost file as the provider says it. OpenAI's as recorded (fixtures/openai_wire_2026-12/error_photo_gone.txt): no code, no param.
inline sp::Step goneAtProvider(bool openai) {
  return sp::httpError(404, openai ? R"({"error":{"message":"Files [x] were not found","type":"invalid_request_error","param":null,"code":null}})"
                                   : R"({"type":"error","error":{"type":"not_found_error","message":"gone"}})");
}
inline void answered404(Chat& c) {
  if (cumuloWire(c.o.wire)) return;   // the router's fake says it by itself
  c.b->model.push(goneAtProvider(c.homeNow()));
}
// Three photos in a chat's first message, then text; the last photo's message in the log.
inline uint64_t threePhotos(Chat& c) {
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  uint64_t q = 0;
  for (const tx::Item& it : engine_tests::storedOf(*c.b))
    if (it.kind == tx::ItemKind::User && !it.parts.empty()) q = it.q;
  talk(c, 14);
  TEST_ASSERT_EQUAL(3, c.uploads);
  return q;
}
// The end, with its restart, and the chat's turns after it. The first request that may name no id that ended.
inline size_t runEnd(Chat& c, FilesApi& api, const EndCase& e, uint64_t photoQ) {
  plain::TurnOutcome out;
  if (e.restart == Restart::Before) powerCut(c);
  if (e.restart == Restart::Before && e.end == End::Compaction) talk(c, 1);   // the ids are back at its first turn
  const bool atNextTurn = endCopies(c, e, photoQ);
  if (e.restart == Restart::AfterDeleted) api.drain();
  const size_t from = c.b->model.requests().size() + refusedOnce(e);
  if (e.end == End::Refused404) answered404(c);
  if (atNextTurn) TXB_OK(c.turn("what was in the first photo?", out));
  if (e.restart == Restart::AfterDeleted) api.drain();
  if (e.restart == Restart::After || e.restart == Restart::AfterDeleted) powerCut(c);
  if (e.restart == Restart::Rebuilt) {   // the table and the queue stay; the other chat was cleared, so there is room again
    api.drain();   // the queue holds 64
    (void)ip::dropChatFileIds("2002", {}, c.b->ms, c.b->epoch);
    api.drain();
    TXB_OK(c.b->powerCycle());
  }
  if (e.end == End::TableFull && refusedOnce(e)) answered404(c);
  if (!overForTheChat(e.end)) TXB_OK(c.turn("and now?", out));
  api.drain();
  return from;
}
// Uploaded again: once, where its photo is still in the conversation and on the card.
inline bool uploadedAgain(const EndCase& e) {
  if (undone(e)) return false;
  return e.end == End::TableFull || e.end == End::Refused404 || e.end == End::KeyChanged || e.end == End::OtherWorkspace ||
         e.end == End::Expiry;
}
inline bool namedSince(const Chat& c, size_t from, const std::string& id) {
  for (size_t i = from; i < c.b->model.requests().size(); ++i)
    if (has(c.b->model.requests()[i].body, "\"file_id\":\"" + id + "\"")) return true;
  return false;
}
inline void oneEnd(const EndCase& e) {
  Opts o{e.wire};
  o.firstKB = e.copiesAfter ? 600 : 0;
  o.copiesAfter = e.copiesAfter;
  Chat c(o);
  if (e.end == End::Compaction) c.b->compactFirst = false;   // the idle step's compaction, at the owner's word
  FilesApi api(c);
  const uint64_t photoQ = threePhotos(c);
  const std::map<std::string, std::string> first = c.ids;
  const size_t from = runEnd(c, api, e, photoQ);
  namesOnlyLiving(c, api, from, e.what);
  for (const auto& f : first) {
    TEST_ASSERT_EQUAL_MESSAGE(undone(e), ip::heldFileId(c.b->chatKey, f.first, c.b->ms) == f.second, e.what);
    TEST_ASSERT_EQUAL_MESSAGE(undone(e), namedSince(c, from, f.second), e.what);
    TEST_ASSERT_EQUAL_MESSAGE(deletedByDevice(e) || e.end == End::Refused404, c.account[f.second].deleted, e.what);
    TEST_ASSERT_EQUAL_MESSAGE(uploadedAgain(e), c.ids[f.first] != f.second, e.what);
    TEST_ASSERT_EQUAL_MESSAGE(uploadedAgain(e) + (!deletedByDevice(e) && api.lives(f.second)), api.copiesOf(f.first), e.what);
  }
  // Left to itself, every one of those copies is gone 30 days after its upload, whatever the device did.
  c.b->advance(kExpiry);
  for (const auto& f : first) TEST_ASSERT_FALSE_MESSAGE(api.lives(f.second, /*anyKey=*/true), e.what);
}
inline EndCase endCase(End end, Restart restart, Wire wire, bool copiesAfter = false) {
  EndCase c{end, restart, {0}, wire, copiesAfter};
  static const char* const kWhen[] = {"no restart", "a restart before", "a restart after", "a restart after the deletions",
                                      "the binding built anew"};
  std::snprintf(c.what, sizeof c.what, "%s: %s, %s%s", wireName(wire), endName(end), kWhen[(int)restart],
                copiesAfter ? ", copies after the reply" : "");
  return c;
}
inline void test_every_way_a_copy_ends_before_and_after_a_restart() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId, Wire::CumuloAnthropic, Wire::CumuloOpenAI})
    for (int e = 0; e < (int)End::kCount; ++e)
      for (int r = 0; r < (int)Restart::kCount; ++r)
        for (const bool copiesAfter : {false, true})   // through Cumulo none is made before the reply (E2-PHO4)
          if (copiesAfter || !cumuloWire(w)) oneEnd(endCase((End)e, (Restart)r, w, copiesAfter));
}

// A compaction ends only the photos its stored summary took: one that fails, is refused by storage or is cut by a restart
// before its summary is stored deletes nothing; the photos of the turns it keeps stay; a photo past the window of 20 stays
// too (a view can show it again).
inline void test_only_a_stored_summary_ends_a_copy() {
  enum { Fails, StorageRefuses, CutByARestart, Stored, kWays };
  for (int way = 0; way < kWays; ++way) {
    Chat c(Opts{Wire::AnthropicId});
    c.b->compactFirst = false;
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("old", out, c.album(10)));
    talk(c, 8);
    TXB_OK(c.turn("new", out, c.album(10)));
    c.b->advance(600);   // cold: past the window of 20 a photo leaves it, not the conversation
    TXB_OK(c.turn("newer", out, c.album(4)));
    TXB_OK(c.turn("newest", out));
    const std::map<std::string, std::string> had = c.ids;
    if (way == Fails) c.b->summarizer.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500, "{}"); });
    if (way == StorageRefuses) c.b->files.refuseAll = true;
    if (way == CutByARestart)
      c.b->files.killWhen = [](const char* d, size_t n) { return std::string(d, n).find("\"thru\":") != std::string::npos; };
    if (c.b->idleDriver->requestManual())
      for (int i = 0; i < 6 && !c.b->killed && c.b->idleDriver->manualPending(); ++i) {
        plain::IdleOutcome o;
        (void)c.b->idle(o);
      }
    c.b->files.refuseAll = false;
    TEST_ASSERT_EQUAL_MESSAGE(way == CutByARestart, c.b->killed, "the cut came where the case says");
    if (way == CutByARestart) {
      ip::loseKeptIdsForTest();
      TXB_OK(c.b->restartAfterCut());
      TXB_OK(c.turn("back again", out));
    }
    const uint64_t thru = coveredThru(c);
    api.drain();
    TEST_ASSERT_EQUAL_MESSAGE(way == Stored, thru > 0, "the case is not what it says");
    std::set<std::string> kept;
    for (const tx::Item& it : engine_tests::storedOf(*c.b))
      if (it.kind == tx::ItemKind::User && it.q > thru)
        for (const tx::Part& p : it.parts) kept.insert(p.ref);
    int gone = 0;
    for (const auto& f : had) {
      TEST_ASSERT_EQUAL_MESSAGE(!kept.count(f.first), c.account[f.second].deleted, f.first.c_str());
      gone += c.account[f.second].deleted;
    }
    TEST_ASSERT_EQUAL_MESSAGE(way == Stored, gone >= 10, "the photos the summary took");
    TEST_ASSERT_TRUE_MESSAGE(kept.size() >= 4, "the newest turns' photos stay");
  }
}

// A restart whose arena cannot hold the whole conversation: the oldest turns are only on storage, and nothing says which
// photos they hold, so the look after the restart ends no copy. Then a first turn after a restart with the clock unset: it
// cannot read head.json's ages, so it uploads again; the first turn with a clock deletes the copies that were left.
inline void test_nothing_ends_on_a_guess_and_no_second_copy_stays() {
  Chat c(Opts{Wire::AnthropicId});
  c.b->compactFirst = false;
  FilesApi api(c);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3)));
  talk(c, 12, 1500);
  c.b->arenaBytes = 12 * 1024;
  powerCut(c);
  TXB_OK(c.turn("and now?", out));
  TEST_ASSERT_TRUE_MESSAGE(c.b->engine->omittedThru() > 0 && coveredThru(c) == 0, "every turn fits: the case proves nothing");
  api.drain();
  for (const auto& a : c.account) TEST_ASSERT_FALSE_MESSAGE(a.second.deleted, "a copy ended on a guess");

  Chat n(Opts{Wire::AnthropicId});
  FilesApi files(n);
  TXB_OK(n.turn("look", out, n.album(3)));
  powerCut(n);
  const uint64_t epoch = n.b->epoch;
  n.b->epoch = 0;
  TXB_OK(n.turn("no clock yet", out));
  n.b->epoch = epoch + 60;
  for (auto& copy : n.account)
    if (!copy.second.born) copy.second.born = epoch;   // the account has a clock of its own
  TXB_OK(n.turn("and now", out));
  files.drain();
  for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_MESSAGE(1, files.copiesOf(refOf(i)), "a second copy stayed");
  namesOnlyLiving(n, files, n.b->model.requests().size() - 1, "the turn with a clock");
}

// head.json of another build (its uploads lived 2 hours: no mark) names ids nobody may use: none is restored, so none is
// named, and nothing is asked of the account for them. Those of another key are never named, and deleted under the key in
// use (E2-PHO2: before, a restart between left them to their 30 days). A home this release does not know: neither.
inline void test_a_record_of_another_build_or_key_is_never_named() {
  ip::loseKeptIdsForTest();
  const uint64_t now = 2000000000ull;
  const auto entry = [&](const char* ref, const char* tail) {
    return std::string(ref) + " file_x " + std::to_string(now - 600) + " " + std::to_string(now - 60) + tail;
  };
  char ours[16];
  std::snprintf(ours, sizeof ours, " %08lx", (unsigned long)(0x1234u ^ ip::kUploadExpiryE2S));
  const std::string later = std::string(ours) + " 7";
  ip::restoreKeptIds("1001", {entry("pa1", ""), entry("pa2", " 0000abcd"), entry("pa3", ours), entry("pa5", later.c_str())}, 700000, now);
  ip::openIds({0, 0x1234u, 300000, 700000, now});
  TEST_ASSERT_EQUAL_STRING("", ip::heldFileId("1001", "pa1", 700000).c_str());
  TEST_ASSERT_EQUAL_STRING("", ip::heldFileId("1001", "pa2", 700000).c_str());
  TEST_ASSERT_EQUAL_STRING("file_x", ip::heldFileId("1001", "pa3", 700000).c_str());
  TEST_ASSERT_EQUAL_STRING("", ip::heldFileId("1001", "pa5", 700000).c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)pv::pendingUploadDeletes(), "another key's copy is deleted, and nothing else asked");
  // Never used since it was kept: rounding to seconds can put its use one second before.
  ip::restoreKeptIds("1002", {"pa4 file_y " + std::to_string(now - 60) + " " + std::to_string(now - 61) + ours}, 700000, now);
  TEST_ASSERT_EQUAL_STRING("file_y", ip::heldFileId("1002", "pa4", 700000).c_str());
  // A /clear asks nothing for the rest either.
  TEST_ASSERT_EQUAL(1, ip::dropChatFileIds("1001", {entry("pa1", ""), entry("pa3", ours), entry("pa5", later.c_str())}, 700000, now));
  TEST_ASSERT_EQUAL(2, (int)pv::pendingUploadDeletes());
  ip::loseKeptIdsForTest();
}

// On the device no idle step follows a turn. A summary stored inside a turn (its request did not fit) ends the photos'
// copies when that turn closes; one stored while another provider's head answers (here the Cumulo router: nothing is
// uploaded there, and the binding is new) ends them as well.
inline void test_a_summary_inside_a_turn_or_on_another_head_ends_the_copies() {
  plain::TurnOutcome out;
  {
    Chat c(Opts{Wire::AnthropicId});
    const uint64_t photoQ = threePhotos(c);
    talk(c, 6, 9000);
    c.b->bodyCapLimit = (uint32_t)c.last().size() / 3;   // the next turn renders over its cap: it compacts inside the turn
    TXB_OK(c.turn("one more", out));
    size_t inTurn = 0;
    const std::vector<tx::Item> items = engine_tests::storedOf(*c.b);   // named: the e item points into it
    for (const std::string& ev : engine_tests::lastEnd(items)->end.events) inTurn += ev == "compact:turn";
    TEST_ASSERT_TRUE_MESSAGE(inTurn && coveredThru(c) >= photoQ, "no summary inside the turn took the photos");
    TEST_ASSERT_EQUAL_MESSAGE(3, (int)pv::pendingUploadDeletes(), "inside a turn");
  }
  Chat c(Opts{Wire::AnthropicId});
  c.b->compactFirst = false;
  (void)threePhotos(c);
  c.b->routed = true;
  TXB_OK(c.b->powerCycle());   // the table and the queue stay: the owner picked another model
  compactNow(c);
  TEST_ASSERT_TRUE(coveredThru(c) > 0);
  TEST_ASSERT_EQUAL_MESSAGE(3, (int)pv::pendingUploadDeletes(), "on another head");
}

// Only a card that says "no such file" for both names tells that a photo was deleted.
inline void test_only_no_such_file_means_a_deleted_photo() {
  char dir[] = "/tmp/fix610XXXXXX";
  TEST_ASSERT_NOT_NULL(::mkdtemp(dir));
  const std::string mount = dir, blobs = mount + "/mem/blobs";
  TEST_ASSERT_EQUAL(0, ::mkdir((mount + "/mem").c_str(), 0700) + ::mkdir(blobs.c_str(), 0700));
  const auto put = [](const std::string& p) {
    FILE* f = std::fopen(p.c_str(), "wb");
    TEST_ASSERT_NOT_NULL(f);
    std::fclose(f);
  };
  put(blobs + "/a1.jpg"), put(blobs + "/a2.bin"), put(mount + "/file");
  TEST_ASSERT_FALSE(plain::photoFileGone(dir, "a1"));
  TEST_ASSERT_FALSE(plain::photoFileGone(dir, "a2"));
  TEST_ASSERT_TRUE(plain::photoFileGone(dir, "a3"));
  TEST_ASSERT_FALSE_MESSAGE(plain::photoFileGone((mount + "/file").c_str(), "a3"), "another error read as deleted");   // ENOTDIR
  TEST_ASSERT_FALSE(plain::photoFileGone(nullptr, "a3"));
  TEST_ASSERT_FALSE(plain::photoFileGone(dir, ""));
  for (const std::string& p : {blobs + "/a1.jpg", blobs + "/a2.bin", mount + "/file"}) (void)std::remove(p.c_str());
  for (const std::string& p : {blobs, mount + "/mem", mount}) (void)::rmdir(p.c_str());
}

// The mark is of the whole account: the host, the base path and the key. Another of any of them, and no id is named.
inline void test_an_id_is_bound_to_its_host_its_path_and_its_key() {
  for (int what = 0; what < 4; ++what) {
    Chat c(Opts{Wire::AnthropicId});
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(1)));
    powerCut(c);
    if (what == 1) c.setKey("sk-fake-second");
    if (what == 2) c.b->headBasePath = "/proxy/v1";
    if (what == 3) c.b->hostOverride = "eu.api.anthropic.com";
    TXB_OK(c.turn("and now?", out));
    TEST_ASSERT_EQUAL_MESSAGE(what ? 2 : 1, c.uploads, std::to_string(what).c_str());
  }
}

// The provider is down for an hour with a whole table of deletions waiting (a /clear): the poll task's idle step asks now
// and then (60 s, then twice as long each time, at most 30 minutes), so between two of them it is free for messages; once
// the provider answers, all go. A copy past its 30 days leaves the queue with no request.
inline void test_a_provider_that_is_down_is_asked_now_and_then_and_every_copy_goes_after() {
  Chat c(Opts{Wire::AnthropicId});
  FilesApi api(c);
  const pv::ProviderDeps pd = api.deps();
  const int n = 48;
  const uint32_t t0 = UINT32_MAX - 20u * 60u * 1000u;   // the uptime clock wraps meanwhile
  c.b->ms = t0;
  for (int i = 0; i < n; ++i) {
    const std::string id = "file_w" + std::to_string(i);
    c.account[id] = Chat::Copy{"pw" + std::to_string(i), c.b->headKeyText, c.b->epoch, false};
    ip::keepFileId("1001", "pw" + std::to_string(i), id, c.b->ms, false);
  }
  TEST_ASSERT_EQUAL(n, ip::dropChatFileIds("1001", {}, c.b->ms, c.b->epoch));
  const auto passes = [&](uint32_t seconds) {   // the poll loop's passes, one a second: how many it had to give to a delete
    int busy = 0;
    for (uint32_t s = 0; s < seconds; ++s, c.b->advance(1))
      if (pv::uploadDeleteDue(c.b->ms)) (void)pv::uploadDeleteStep(pd, c.b->ms), ++busy;
    return busy;
  };
  api.down[0] = 503;
  TEST_ASSERT_TRUE_MESSAGE(passes(3600) <= 6, "a provider that is down was asked again and again");
  TEST_ASSERT_TRUE(api.asked >= 3 && api.asked <= 6);
  TEST_ASSERT_EQUAL(n, (int)pv::pendingUploadDeletes());
  api.down[0] = 0;
  api.asked = 0;
  (void)passes(1800 + n);
  TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  TEST_ASSERT_EQUAL(n, api.asked);
  for (const auto& a : c.account) TEST_ASSERT_TRUE_MESSAGE(a.second.deleted, a.first.c_str());

  // Down for 30 days: the copies went by themselves; the queue empties with no request.
  ip::keepFileId("1001", "px", "file_x", c.b->ms, false);
  TEST_ASSERT_EQUAL(1, ip::dropChatFileIds("1001", {}, c.b->ms, c.b->epoch));
  c.b->advance(kExpiry);
  api.asked = 0;
  (void)passes(1);
  TEST_ASSERT_EQUAL(0, (int)pv::pendingUploadDeletes());
  TEST_ASSERT_EQUAL_MESSAGE(0, api.asked, "a copy that was gone by itself was asked for");

  std::string src;   // the device's idle step is these two functions (Arduino code no host test runs)
  if (FILE* f = std::fopen("src/agent/adapters/image_vision.cpp", "rb")) {
    char buf[4096];
    for (size_t got; (got = std::fread(buf, 1, sizeof buf, f)) > 0;) src.append(buf, got);
    std::fclose(f);
  }
  TEST_ASSERT_TRUE(has(src, "return providers::uploadDeleteDue(now)") &&
                   has(src, "static void deleteOne(uint32_t) { orchestrator::photoDeleteStep(); }"));
  TEST_ASSERT_TRUE(has(src, "if (deleteDue(now) || providers::keptUploadsDue(now)) return true;"));
  // Review S3, S5: a deletion gives way to a waiting message as a copy does; what asks and what deletes ask one function.
  TEST_ASSERT_TRUE(has(src, "return providers::uploadDeleteDue(now) && !telegram::messageWaiting(); }"));
  TEST_ASSERT_TRUE(has(src, "if (deleteDue(now)) return deleteOne(now);"));
}

// Lane E2-FIX612: one photo of an album the provider always answers 400 for. Which of the two it is nobody knows, so
// neither is kept refused, and each message pays one refused request. A 400 says nothing of the copies (a lost id is a
// 404), so after the first message nothing is uploaded and nothing deleted, and the ids stay.
inline void badPhotoInView(Wire w) {
  Chat c(Opts{w});
  plain::TurnOutcome out;
  c.b->model.respondWith([](const sp::Recorded& r, size_t) {
    return Chat::namedId(r.body, 1).empty() ? sp::say("ok") : sp::httpError(400, errBody("invalid_request_error", "x"));
  });
  const std::vector<tx::Part> parts = c.album(2);
  std::map<std::string, std::string> first;
  for (int message = 1; message <= 4; ++message) {
    const std::string what = std::string(wireName(w)) + ", message " + std::to_string(message);
    const size_t before = c.b->model.requests().size();
    c.b->advance(60);
    TXB_OK(c.turnWith(what, out, message == 1 ? parts : std::vector<tx::Part>{}, {}));
    if (message == 1) first = c.ids;
    TEST_ASSERT_TRUE_MESSAGE(out.delivered, what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(before + 2, c.b->model.requests().size(), what.c_str());   // refused once, then as lines
    TEST_ASSERT_EQUAL_MESSAGE(2, c.uploads, what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)pv::pendingUploadDeletes(), what.c_str());
    for (int i = 0; i < 2; ++i) {
      const std::string id = first[refOf(i)];
      TEST_ASSERT_TRUE_MESSAGE(has(c.b->model.requests()[before].body, "\"file_id\":\"" + id + "\""), what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(id.c_str(), ip::heldFileId(c.b->chatKey, refOf(i), c.b->ms).c_str(), what.c_str());
    }
  }
}
inline void test_a_bad_photo_in_view_uploads_and_deletes_nothing_again() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) badPhotoInView(w);
}

inline void run7() {
  RUN_TEST(test_a_bad_photo_in_view_uploads_and_deletes_nothing_again);
  RUN_TEST(test_every_way_a_copy_ends_before_and_after_a_restart);
  RUN_TEST(test_only_a_stored_summary_ends_a_copy);
  RUN_TEST(test_nothing_ends_on_a_guess_and_no_second_copy_stays);
  RUN_TEST(test_a_summary_inside_a_turn_or_on_another_head_ends_the_copies);
  RUN_TEST(test_only_no_such_file_means_a_deleted_photo);
  RUN_TEST(test_a_record_of_another_build_or_key_is_never_named);
  RUN_TEST(test_an_id_is_bound_to_its_host_its_path_and_its_key);
  RUN_TEST(test_a_provider_that_is_down_is_asked_now_and_then_and_every_copy_goes_after);
}

}  // namespace photo_budget_tests
