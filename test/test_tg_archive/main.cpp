// Telegram archive (lane R): host tests for the naming, the raw page splitter, the
// content policy class, inbound capture with replay dedupe, the streamed download
// path, outbound capture, the resume pass, storage pressure, the retention
// exemption, and the outbound send-site count over telegram.cpp.
#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "fakes.h"
#include "nimbus/orch/episodic_log.h"
#include "nimbus/orch/retention.h"
#include "nimbus/tg_archive.h"
#include "nimbus/tg_updates.h"

using namespace nimbus::tgarc;
using fakes::Card;
using fakes::TgSource;

// Every allocation counted (ruling 172 A's test reads it around one mediaPage call).
namespace e2z78 { extern long g_news; }
void* operator new(std::size_t n) {
  ++e2z78::g_news;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

void setUp() {}
void tearDown() {}

namespace {

const int64_t kOct18 = 1792330000;   // 2026-10-18, mid-morning UTC

std::string update(long long id, const std::string& chat, long long date, const std::string& body,
                   const std::string& extra = "") {
  char head[256];
  std::snprintf(head, sizeof head,
                "{\"update_id\":%lld,\"message\":{\"message_id\":%lld,\"from\":{\"id\":42,"
                "\"first_name\":\"Sam\"},\"chat\":{\"id\":%s,\"type\":\"private\"},\"date\":%lld",
                id, id + 1000, chat.c_str(), date);
  return std::string(head) + extra + (body.empty() ? "" : "," + body) + "}}";
}

std::string page(const std::vector<std::string>& ups) {
  std::string s = "{\"ok\":true,\"result\":[";
  for (size_t i = 0; i < ups.size(); ++i) s += (i ? "," : "") + ups[i];
  return s + "]}";
}

std::string text(const char* t) { return std::string("\"text\":\"") + t + "\""; }

uint32_t g_ms = 0;
uint32_t fakeMs() { return g_ms; }

Step step(Archive& a, TgSource& src, uint32_t budget = 0xFFFFFFFFu, size_t cap = 4096) {
  static std::vector<uint8_t> buf(64 * 1024);
  return a.downloadStep(src, buf.data(), cap, budget, fakeMs, [] { return false; });
}

void drain(Archive& a, TgSource& src) {
  for (int i = 0; i < 200 && a.pending(); ++i) step(a, src);
}

JsonDocument parseLine(const std::string& l) {
  JsonDocument d;
  TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, l), l.c_str());
  return d;
}

std::string idx(const std::string& chat, const std::string& day) { return indexPathOf(chat, day); }

}  // namespace

// ---- names --------------------------------------------------------------------

static void test_archive_path_predicate() {
  TEST_ASSERT_TRUE(isArchivePath("/mem/tg"));
  TEST_ASSERT_TRUE(isArchivePath("/mem/tg/123/2026-10-18/5.json"));
  TEST_ASSERT_FALSE(isArchivePath("/mem/tgx/1"));
  TEST_ASSERT_FALSE(isArchivePath("/mem/blobs/ab.jpg"));
  TEST_ASSERT_FALSE(isArchivePath("/mem/episodic/2026-10-18.jsonl"));
  TEST_ASSERT_FALSE(isArchivePath("/mem"));
  // The archive lives inside the durable store root the factory sweep removes.
  TEST_ASSERT_EQUAL_INT(0, std::string(kRoot).compare(0, 5, "/mem/"));
}

static void test_names_and_days() {
  TEST_ASSERT_TRUE(validChatDir("6098532481"));
  TEST_ASSERT_TRUE(validChatDir("-1001234567890"));
  TEST_ASSERT_TRUE(validChatDir("restored"));
  TEST_ASSERT_FALSE(validChatDir("web"));
  TEST_ASSERT_FALSE(validChatDir("serial"));
  TEST_ASSERT_FALSE(validChatDir(""));
  TEST_ASSERT_FALSE(validChatDir("-"));
  TEST_ASSERT_FALSE(validChatDir("../etc"));
  TEST_ASSERT_TRUE(validDay("2026-10-18"));
  TEST_ASSERT_TRUE(validDay("undated"));
  TEST_ASSERT_FALSE(validDay("2026-13-01"));
  TEST_ASSERT_FALSE(validDay("2026-10-1x"));
  TEST_ASSERT_TRUE(validItemName("123.jpg"));
  TEST_ASSERT_TRUE(validItemName("o7.json"));
  TEST_ASSERT_FALSE(validItemName("../x"));
  TEST_ASSERT_FALSE(validItemName(".pressure"));
  TEST_ASSERT_FALSE(validItemName("a/b"));
  TEST_ASSERT_EQUAL_STRING("2026-10-18", dayFromEpoch(kOct18).c_str());
  TEST_ASSERT_EQUAL_STRING("1970-01-01" == dayFromEpoch(0) ? "x" : "undated", dayFromEpoch(0).c_str());
  TEST_ASSERT_EQUAL_STRING("undated", dayFromEpoch(5000).c_str());   // an unset device clock
  TEST_ASSERT_EQUAL_STRING("/mem/tg/42/2026-10-18/index.jsonl", indexPathOf("42", "2026-10-18").c_str());
  TEST_ASSERT_EQUAL_UINT32(1, nextOutSeq({}));
  TEST_ASSERT_EQUAL_UINT32(10, nextOutSeq({"o9.json", "o3.jpg", "123.json", "index.jsonl", "o.json", "oX.json"}));
}

// TGINJECT (test builds): "LOCAL_/mem/..." names a card file; nothing else does.
static void test_local_inject_path() {
  std::string path;
  TEST_ASSERT_TRUE(localInjectPath("LOCAL_/mem/inject/p1.jpg", path));
  TEST_ASSERT_EQUAL_STRING("/mem/inject/p1.jpg", path.c_str());
  for (const char* bad : {"LOCAL_/etc/passwd", "LOCAL_/mem/../log/x", "LOCAL_mem/x", "LOCAL_/mem/a b",
                          "LOCAL_/mem/", "AgACAgQAAxkBAAI", "local_/mem/x", "LOCAL_/mem/x?y"})
    TEST_ASSERT_FALSE_MESSAGE(localInjectPath(bad, path), bad);
}

// ---- raw page splitter --------------------------------------------------------

static void test_split_result_spans() {
  const std::string u1 = update(1, "5", kOct18, text("a ] } [ { \\\" tricky"));
  const std::string u2 = update(2, "5", kOct18, "\"photo\":[{\"file_id\":\"x\",\"width\":1,\"height\":1}]");
  const std::string body = "{\"ok\":true, \"result\" : [ " + u1 + " ,\n" + u2 + " ] }";
  std::vector<Span> sp;
  TEST_ASSERT_TRUE(splitResult(body.data(), body.size(), sp));
  TEST_ASSERT_EQUAL_INT(2, (int)sp.size());
  TEST_ASSERT_EQUAL_STRING(u1.c_str(), body.substr(sp[0].off, sp[0].len).c_str());
  TEST_ASSERT_EQUAL_STRING(u2.c_str(), body.substr(sp[1].off, sp[1].len).c_str());
  // "result" may come before "ok"; an empty result is a valid page with nothing in it.
  const std::string b2 = "{\"result\":[],\"ok\":true}";
  TEST_ASSERT_TRUE(splitResult(b2.data(), b2.size(), sp));
  TEST_ASSERT_EQUAL_INT(0, (int)sp.size());
  // A body cut mid-update keeps only the whole updates before the cut.
  const std::string cut = body.substr(0, body.size() - 20);
  TEST_ASSERT_FALSE(splitResult(cut.data(), cut.size(), sp));
  TEST_ASSERT_EQUAL_INT(1, (int)sp.size());
  const std::string notOk = "{\"ok\":false,\"description\":\"Unauthorized\"}";
  TEST_ASSERT_FALSE(splitResult(notOk.data(), notOk.size(), sp));
}

static void test_meta_largest_photo_and_album_fields() {
  const std::string u = update(77, "-100200", kOct18,
      "\"photo\":[{\"file_id\":\"small\",\"file_size\":1200,\"width\":90,\"height\":67},"
      "{\"file_id\":\"mid\",\"file_size\":90000,\"width\":1280,\"height\":960},"
      "{\"file_id\":\"big\",\"file_unique_id\":\"U\",\"file_size\":2100000,\"width\":2560,\"height\":1920}],"
      "\"caption\":\"dinner\"", ",\"media_group_id\":\"13579\"");
  InMeta m;
  TEST_ASSERT_TRUE(parseUpdateMeta(u.data(), u.size(), m));
  TEST_ASSERT_EQUAL_INT64(77, m.updateId);
  TEST_ASSERT_EQUAL_STRING("message", m.updateType.c_str());
  TEST_ASSERT_EQUAL_STRING("-100200", m.chat.c_str());
  TEST_ASSERT_EQUAL_STRING("Sam", m.from.c_str());
  TEST_ASSERT_EQUAL_STRING("42", m.fromId.c_str());
  TEST_ASSERT_EQUAL_INT64(1077, m.messageId);
  TEST_ASSERT_EQUAL_INT64(kOct18, m.date);
  TEST_ASSERT_EQUAL_STRING("13579", m.mediaGroupId.c_str());
  TEST_ASSERT_TRUE(m.content == Content::Photo);
  TEST_ASSERT_TRUE(m.hasMedia);
  // The largest rendition, never the model path's budget-bound one (that would be "mid").
  TEST_ASSERT_EQUAL_STRING("big", m.media.fileId.c_str());
  TEST_ASSERT_EQUAL_UINT64(2100000, m.media.size);
  TEST_ASSERT_EQUAL_STRING("jpg", mediaExt(m.media).c_str());
  // An edit carries its edit time.
  const std::string e = "{\"update_id\":9,\"edited_message\":{\"message_id\":3,\"chat\":{\"id\":5},"
                        "\"date\":100,\"edit_date\":" + std::to_string(kOct18) + ",\"text\":\"fixed\"}}";
  TEST_ASSERT_TRUE(parseUpdateMeta(e.data(), e.size(), m));
  TEST_ASSERT_TRUE(m.edited);
  TEST_ASSERT_EQUAL_INT64(kOct18, m.date);
  // A non-message update keeps its type, chat and sender.
  const std::string cb = "{\"update_id\":10,\"callback_query\":{\"id\":\"q\",\"from\":{\"id\":7,\"first_name\":\"Al\"},"
                         "\"message\":{\"message_id\":1,\"date\":" + std::to_string(kOct18) + ",\"chat\":{\"id\":5}}}}";
  TEST_ASSERT_TRUE(parseUpdateMeta(cb.data(), cb.size(), m));
  TEST_ASSERT_EQUAL_STRING("callback_query", m.updateType.c_str());
  TEST_ASSERT_EQUAL_STRING("5", m.chat.c_str());
  TEST_ASSERT_EQUAL_INT64(kOct18, m.date);
  // Not an update.
  TEST_ASSERT_FALSE(parseUpdateMeta("{\"x\":1}", 7, m));
  TEST_ASSERT_FALSE(parseUpdateMeta("[1]", 3, m));
}

static void test_media_ext_never_shadows_a_record() {
  Media m;
  m.type = Content::Document;
  m.fileName = "data.JSON";
  TEST_ASSERT_EQUAL_STRING("json.bin", mediaExt(m).c_str());
  m.fileName = "report.pdf";
  TEST_ASSERT_EQUAL_STRING("pdf", mediaExt(m).c_str());
  m.fileName = "noext";
  m.mime = "image/png";
  TEST_ASSERT_EQUAL_STRING("png", mediaExt(m).c_str());
  m.mime = "";
  TEST_ASSERT_EQUAL_STRING("bin", mediaExt(m).c_str());
  m.fileName = "../../x.p/df";
  TEST_ASSERT_EQUAL_STRING("bin", mediaExt(m).c_str());
}

// ---- the class rule: every type is archived or explicitly not archived ----------

// One raw message body per content type. A new Content value without a fixture
// here fails test_every_content_type_is_archived_or_explicitly_not.
struct Fixture { Content c; const char* body; };
static const Fixture kFixtures[] = {
    {Content::Text, "\"text\":\"hello\""},
    {Content::Photo, "\"photo\":[{\"file_id\":\"F-photo\",\"file_size\":10,\"width\":90,\"height\":90},{\"file_id\":\"F-photo-big\",\"file_size\":40,\"width\":900,\"height\":900}]"},
    {Content::Document, "\"document\":{\"file_id\":\"F-document\",\"file_name\":\"notes.pdf\",\"mime_type\":\"application/pdf\",\"file_size\":40}"},
    {Content::Voice, "\"voice\":{\"file_id\":\"F-voice\",\"mime_type\":\"audio/ogg\",\"file_size\":40,\"duration\":2}"},
    {Content::Audio, "\"audio\":{\"file_id\":\"F-audio\",\"mime_type\":\"audio/mpeg\",\"file_name\":\"song.mp3\",\"file_size\":40}"},
    {Content::Video, "\"video\":{\"file_id\":\"F-video\",\"mime_type\":\"video/mp4\",\"file_size\":40,\"width\":64,\"height\":48}"},
    {Content::VideoNote, "\"video_note\":{\"file_id\":\"F-video_note\",\"length\":240,\"file_size\":40}"},
    {Content::Sticker, "\"sticker\":{\"file_id\":\"F-sticker\",\"is_animated\":true,\"is_video\":false,\"file_size\":40}"},
    {Content::Animation, "\"animation\":{\"file_id\":\"F-animation\",\"mime_type\":\"video/mp4\",\"file_size\":40},\"document\":{\"file_id\":\"F-animation\",\"mime_type\":\"video/mp4\"}"},
    {Content::Location, "\"location\":{\"latitude\":51.5,\"longitude\":-0.12}"},
    {Content::Contact, "\"contact\":{\"phone_number\":\"+10000000000\",\"first_name\":\"A\"}"},
    {Content::Venue, "\"venue\":{\"location\":{\"latitude\":1,\"longitude\":2},\"title\":\"T\",\"address\":\"A\"},\"location\":{\"latitude\":1,\"longitude\":2}"},
    {Content::Poll, "\"poll\":{\"id\":\"1\",\"question\":\"Q\",\"options\":[]}"},
    {Content::Dice, "\"dice\":{\"emoji\":\"\\u2680\",\"value\":3}"},
    {Content::Service, "\"new_chat_title\":\"Team\""},
    {Content::Story, "\"story\":{\"chat\":{\"id\":1},\"id\":5}"},
    {Content::PaidMedia, "\"paid_media\":{\"star_count\":1,\"paid_media\":[]}"},
    {Content::Game, "\"game\":{\"title\":\"G\",\"description\":\"d\",\"photo\":[]}"},
    {Content::Invoice, "\"invoice\":{\"title\":\"I\",\"description\":\"d\",\"start_parameter\":\"s\",\"currency\":\"USD\",\"total_amount\":1}"},
    {Content::Unknown, "\"checklist\":{\"title\":\"c\"}"},
};

// One raw message body per content type. A new Content value without a fixture
// here fails test_every_content_type_is_archived_or_explicitly_not.
static const char* fixtureFor(Content c) {
  for (const Fixture& f : kFixtures)
    if (f.c == c) return f.body;
  return nullptr;
}

static void test_every_parser_kind_has_an_archive_decision() {
  using K = nimbus::tg::Attachment::Kind;
  for (int k = 0; k < (int)K::Count; ++k) {
    const Content c = contentForKind((K)k);
    char msg[64];
    std::snprintf(msg, sizeof msg, "parser kind %d has no archive decision", k);
    TEST_ASSERT_TRUE_MESSAGE(contentInfo(c).policy != Policy::Unknown, msg);
  }
  // The sentinel itself has none (this is what a new kind would read).
  TEST_ASSERT_TRUE(contentInfo(contentForKind(K::Count)).policy == Policy::Unknown);
}

static void test_every_content_type_is_archived_or_explicitly_not() {
  for (int ci = 0; ci < (int)Content::Count; ++ci) {
    const Content c = (Content)ci;
    const ContentInfo info = contentInfo(c);
    char msg[96];
    std::snprintf(msg, sizeof msg, "content %d (%s)", ci, info.name);
    TEST_ASSERT_TRUE_MESSAGE(info.policy != Policy::Unknown, msg);
    const char* body = fixtureFor(c);
    TEST_ASSERT_NOT_NULL_MESSAGE(body, msg);
    Card card;
    Archive a(card);
    TgSource src;
    src.files["F-" + std::string(info.name)] = fakes::bytes(40, (uint32_t)ci);
    src.files["F-photo-big"] = fakes::bytes(40, 99);
    const std::string p = page({update(100 + ci, "5", kOct18, body)});
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, a.captureInboundPage(p.data(), p.size(), {kOct18, 0}), msg);
    InMeta m;
    const std::string u = update(100 + ci, "5", kOct18, body);
    TEST_ASSERT_TRUE(parseUpdateMeta(u.data(), u.size(), m));
    TEST_ASSERT_TRUE_MESSAGE(m.content == c, msg);
    drain(a, src);
    const std::vector<std::string> rows = card.lines(idx("5", "2026-10-18"));
    TEST_ASSERT_TRUE_MESSAGE(!rows.empty(), msg);
    JsonDocument row = parseLine(rows[0]);
    const std::string st = row["st"] | "";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(info.name, (row["kind"] | ""), msg);
    TEST_ASSERT_TRUE_MESSAGE(card.files.count("/mem/tg/5/2026-10-18/" + std::to_string(100 + ci) + ".json"), msg);
    if (info.policy == Policy::Download) {
      TEST_ASSERT_EQUAL_STRING_MESSAGE("pending", st.c_str(), msg);
      const std::string file = row["file"] | "";
      TEST_ASSERT_TRUE_MESSAGE(card.files.count("/mem/tg/5/2026-10-18/" + file), msg);
      JsonDocument ev = parseLine(rows.back());
      TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", (ev["st"] | ""), msg);
    } else if (info.policy == Policy::RawOnly) {
      TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", st.c_str(), msg);
      TEST_ASSERT_TRUE_MESSAGE(row["file"].isNull(), msg);
    } else {
      TEST_ASSERT_EQUAL_STRING_MESSAGE((std::string("not archived: ") + info.name).c_str(), st.c_str(), msg);
    }
  }
}

// ---- inbound capture and replay dedupe ----------------------------------------

static void test_inbound_writes_raw_update_and_index_row() {
  Card card;
  Archive a(card);
  const std::string u = update(500, "6098", kOct18, text("hi there"));
  const std::string p = page({u});
  TEST_ASSERT_EQUAL_INT(1, a.captureInboundPage(p.data(), p.size(), {0, 0}));
  // The raw update exactly as it arrived.
  TEST_ASSERT_EQUAL_STRING(u.c_str(), card.files["/mem/tg/6098/2026-10-18/500.json"].c_str());
  const auto rows = card.lines(idx("6098", "2026-10-18"));
  TEST_ASSERT_EQUAL_INT(1, (int)rows.size());
  JsonDocument r = parseLine(rows[0]);
  TEST_ASSERT_EQUAL_STRING("in", r["dir"] | "");
  TEST_ASSERT_EQUAL_INT64(500, r["u"] | 0ll);
  TEST_ASSERT_EQUAL_STRING("6098", r["chat"] | "");
  TEST_ASSERT_EQUAL_STRING("Sam", r["from"] | "");
  TEST_ASSERT_EQUAL_INT64(1500, r["mid"] | 0ll);
  TEST_ASSERT_EQUAL_INT64(kOct18, r["date"] | 0ll);
  TEST_ASSERT_EQUAL_STRING("text", r["kind"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", r["st"] | "");
  TEST_ASSERT_EQUAL_INT(0, card.violations);
  // No temp file is left behind.
  for (const auto& kv : card.files) TEST_ASSERT_FALSE(fakes::endsWith(kv.first, ".tmp"));
}

static void test_replay_of_the_same_page_adds_nothing() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["P"] = fakes::bytes(3000, 1);
  const std::string p = page({update(1, "9", kOct18, text("one")),
                              update(2, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":9,\"height\":9}]"),
                              update(3, "9", kOct18, "\"text\":\"/help\"")});
  TEST_ASSERT_EQUAL_INT(3, a.captureInboundPage(p.data(), p.size(), {kOct18, 0}));
  drain(a, src);
  const auto before = card.files;
  for (int replay = 0; replay < 3; ++replay)
    TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(p.data(), p.size(), {kOct18, 0}));
  // A fresh boot (new engine, no RAM state) dedupes by name all the same.
  Archive b(card);
  TEST_ASSERT_EQUAL_INT(0, b.captureInboundPage(p.data(), p.size(), {kOct18, 0}));
  TEST_ASSERT_TRUE(before == card.files);
  TEST_ASSERT_EQUAL_UINT32(9, a.stats().dupes);
  TEST_ASSERT_EQUAL_UINT32(3, b.stats().dupes);
  TEST_ASSERT_EQUAL_UINT32(0, b.pending());
  TEST_ASSERT_EQUAL_INT(0, card.violations);
}

static void test_replay_restores_an_index_line_lost_to_a_crash() {
  Card card;
  Archive a(card);
  const std::string p = page({update(11, "9", kOct18, text("x"))});
  a.captureInboundPage(p.data(), p.size(), {0, 0});
  card.files[idx("9", "2026-10-18")].clear();   // the crash: raw written, line lost
  Archive b(card);
  TEST_ASSERT_EQUAL_INT(0, b.captureInboundPage(p.data(), p.size(), {0, 0}));
  TEST_ASSERT_EQUAL_UINT32(1, b.stats().repaired);
  TEST_ASSERT_EQUAL_INT(1, (int)card.lines(idx("9", "2026-10-18")).size());
  // And only once.
  b.captureInboundPage(p.data(), p.size(), {0, 0});
  TEST_ASSERT_EQUAL_INT(1, (int)card.lines(idx("9", "2026-10-18")).size());
}

// The repair runs with the trust of the update being repaired, never the previous
// one's: a stranger's photo repaired right after an owner's update is not fetched.
static void test_repair_uses_this_updates_trust() {
  Card card;
  auto trust = [](const std::string& c) { return c == "9" ? Trust::Allowed : Trust::Stranger; };
  const std::string photo = "\"photo\":[{\"file_id\":\"P\",\"width\":9,\"height\":9}]";
  const std::string stranger = page({update(31, "666", kOct18, photo)});
  {
    Archive a(card);
    a.setTrust(trust);
    a.captureInboundPage(stranger.data(), stranger.size(), {0, 0});
  }
  card.files[idx("666", "2026-10-18")].clear();   // the crash
  Archive b(card);
  b.setTrust(trust);
  const std::string owner = page({update(30, "9", kOct18, text("hi")), update(31, "666", kOct18, photo)});
  b.captureInboundPage(owner.data(), owner.size(), {0, 0});
  TEST_ASSERT_EQUAL_UINT32(1, b.stats().repaired);
  TEST_ASSERT_EQUAL_UINT32(0, b.pending());   // nothing queued for the stranger
  JsonDocument r = parseLine(card.lines(idx("666", "2026-10-18"))[0]);
  TEST_ASSERT_EQUAL_STRING("not archived: sender not on the allowlist", r["st"] | "");
}

static void test_secrets_never_reach_the_card() {
  Card card;
  Archive a(card);
  const std::string token = std::string("12345:") + "AAFakeTokenForTests";
  const std::string key = std::string("sk-ant-") + "fakekeyfortests0000";
  a.setRedactions({token, key, "short"});
  // Inbound, outbound text, an outbound caption and a source path all carry one.
  const std::string p = page({update(4, "9", kOct18, std::string("\"text\":\"leak ") + token + "\"")});
  a.captureInboundPage(p.data(), p.size(), {0, 0});
  a.captureOutText("9", "my key is " + key, "send", {kOct18, 0});
  Card lfs;
  lfs.mkdirs("/a");
  lfs.files["/a/x.txt"] = "file";
  a.captureOutMedia(OutMedia{"9", "document", "/a/x.txt", "token " + token, "document"}, lfs, {kOct18, 0});
  for (const auto& kv : card.files) {
    TEST_ASSERT_EQUAL(std::string::npos, kv.second.find(token));
    TEST_ASSERT_EQUAL(std::string::npos, kv.second.find(key));
  }
  TEST_ASSERT_NOT_EQUAL(std::string::npos, card.files["/mem/tg/9/2026-10-18/4.json"].find("[redacted]"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, card.files["/mem/tg/9/2026-10-18/o1.json"].find("[redacted]"));
}

// A sender name or text with raw control bytes still makes valid index lines.
static void test_control_bytes_keep_the_index_valid() {
  Card card;
  Archive a(card);
  std::string u = update(5, "9", kOct18, text("ok"));
  const size_t at = u.find("Sam");
  u.replace(at, 3, std::string("S\x01a\x1fm"));   // raw bytes, as a lax sender could produce
  const std::string p = page({u});
  a.captureInboundPage(p.data(), p.size(), {0, 0});
  for (const auto& l : card.lines(idx("9", "2026-10-18"))) {
    for (char c : l) TEST_ASSERT_TRUE((unsigned char)c >= 0x20);
    parseLine(l);
  }
  TEST_ASSERT_EQUAL_STRING("a\\u0001b", escapeControls(std::string("a\x01" "b")).c_str());
}

static void test_album_items_share_a_group_and_keep_their_own_names() {
  Card card;
  Archive a(card);
  TgSource src;
  std::vector<std::string> ups;
  for (int i = 0; i < 3; ++i) {
    const std::string id = "A" + std::to_string(i);
    src.files[id] = fakes::bytes(1000 + (size_t)i, (uint32_t)i);
    ups.push_back(update(20 + i, "9", kOct18,
                         "\"photo\":[{\"file_id\":\"" + id + "\",\"width\":9,\"height\":9}]" +
                             (i == 0 ? ",\"caption\":\"all of this\"" : ""),
                         ",\"media_group_id\":\"777\""));
  }
  const std::string p = page(ups);
  TEST_ASSERT_EQUAL_INT(3, a.captureInboundPage(p.data(), p.size(), {0, 0}));
  drain(a, src);
  for (int i = 0; i < 3; ++i) {
    const std::string f = "/mem/tg/9/2026-10-18/" + std::to_string(20 + i) + ".jpg";
    TEST_ASSERT_TRUE(card.files.count(f));
    TEST_ASSERT_EQUAL_UINT64(1000 + (size_t)i, card.files[f].size());
  }
  int grouped = 0;
  for (const auto& l : card.lines(idx("9", "2026-10-18"))) {
    JsonDocument d = parseLine(l);
    if (std::string(d["mg"] | "") == "777") ++grouped;
  }
  TEST_ASSERT_EQUAL_INT(3, grouped);
}

static void test_strangers_are_text_only_and_capped() {
  Card card;
  Archive a(card);
  a.setTrust([](const std::string& c) { return c == "9" ? Trust::Allowed : Trust::Stranger; });
  TgSource src;
  src.files["P"] = fakes::bytes(100, 1);
  const std::string photo = "\"photo\":[{\"file_id\":\"P\",\"width\":9,\"height\":9}]";
  const std::string p1 = page({update(1, "666", kOct18, photo), update(2, "9", kOct18, photo)});
  TEST_ASSERT_EQUAL_INT(2, a.captureInboundPage(p1.data(), p1.size(), {0, 0}));
  TEST_ASSERT_EQUAL_UINT32(1, a.pending());   // only the allowed chat's photo
  drain(a, src);
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/2.jpg"));
  TEST_ASSERT_FALSE(card.files.count("/mem/tg/666/2026-10-18/1.jpg"));
  JsonDocument r = parseLine(card.lines(idx("666", "2026-10-18"))[0]);
  TEST_ASSERT_EQUAL_STRING("not archived: sender not on the allowlist", r["st"] | "");
  // A flood from one stranger stops at the per-chat cap; the owner's chat never does.
  for (long long i = 0; i < 200; ++i) {
    const std::string p = page({update(100 + i, "666", kOct18, text("spam")), update(1000 + i, "9", kOct18, text("me"))});
    a.captureInboundPage(p.data(), p.size(), {0, 0});
  }
  TEST_ASSERT_EQUAL_size_t(kStrangerDailyCap, card.lines(idx("666", "2026-10-18")).size());
  TEST_ASSERT_EQUAL_size_t(201, card.lines(idx("9", "2026-10-18")).size() - 1);   // + the photo's event
  TEST_ASSERT_TRUE(a.stats().strangerSkipped > 0);
}

// Lane E2-SML3: a chat taken off the list while its photos' full sizes wait. Nothing more of it is asked for: not a photo
// not begun, not one half fetched, not one the turn holds a copy of, and not after a restart, which reads the queue from
// the card. The other chat's come as before, and so do his own when nobody was removed.
static void test_a_removed_chats_media_is_not_fetched_any_more() {
  for (const bool removed : {true, false})
    for (const int at : {0, 1, 2, 3}) {   // not begun; half fetched; the turn's copy held; a restart after the removal
      const std::string what = (removed ? "removed, " : "still allowed, ") + std::to_string(at);
      Card card;
      bool allowed = true;
      const auto trust = [&allowed](const std::string& c) { return c == "9" || allowed ? Trust::Allowed : Trust::Stranger; };
      std::unique_ptr<Archive> a(new Archive(card));
      a->setTrust(trust);
      TgSource src;
      for (const char* id : {"P", "Q", "MINE"}) src.files[id] = fakes::bytes(9000, 1);
      const auto photo = [](const char* id) { return std::string("\"photo\":[{\"file_id\":\"") + id + "\",\"width\":9,\"height\":9}]"; };
      const std::string p = page({update(1, "7", kOct18, photo("P")), update(2, "7", kOct18, photo("Q")), update(3, "9", kOct18, photo("MINE"))});
      TEST_ASSERT_EQUAL_INT(3, a->captureInboundPage(p.data(), p.size(), {0, 0}));
      uint8_t buf[4096];
      uint32_t ms = 0;
      const std::function<uint32_t()> now = [&ms] { return ms += 10; };
      if (at == 1) TEST_ASSERT_EQUAL((int)Step::Partial, (int)a->downloadStep(src, buf, sizeof buf, 1, now, [] { return false; }));
      if (at == 2) {
        card.files["/mem/blobs/held.jpg"] = fakes::bytes(500, 2);
        a->holdCopy(1, "small", "/mem/blobs/held.jpg", 500);
      }
      allowed = !removed;
      const size_t asked = src.opened.size();
      if (at == 3) {
        a.reset(new Archive(card));
        a->setTrust(trust);
        TEST_ASSERT_EQUAL_INT(3, a->resumePending());
      }
      drain(*a, src);
      size_t his = 0;
      for (size_t i = asked; i < src.opened.size(); ++i) his += src.opened[i] != "MINE";
      TEST_ASSERT_EQUAL_MESSAGE(removed, his == 0, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!removed, card.files.count("/mem/tg/7/2026-10-18/1.jpg") > 0, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)card.files.count("/mem/tg/7/2026-10-18/1.jpg.part"), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(card.files.count("/mem/tg/9/2026-10-18/3.jpg") > 0, what.c_str());
      // Allowed again, and a restart: what was given up stays so.
      if (!removed) continue;
      allowed = true;
      Archive later(card);
      later.setTrust(trust);
      TEST_ASSERT_EQUAL_MESSAGE(0, later.resumePending(), what.c_str());
    }
}

// The same for every kind of file (the board saw a voice note fetched 8 s after the removal): the access is asked where a
// job's download begins, not only where its message was recorded. What was saved before the removal stays, the messages too.
static void test_a_removed_chats_file_of_any_kind_is_not_fetched() {
  for (const char* kind : {"document", "voice", "audio", "video", "video_note", "sticker", "animation"}) {
    Card card;
    bool allowed = true;
    Archive a(card);
    a.setTrust([&allowed](const std::string&) { return allowed ? Trust::Allowed : Trust::Stranger; });
    TgSource src;
    src.files["BEFORE"] = src.files["AFTER"] = fakes::bytes(3000, 1);
    const auto file = [kind](const char* id) { return std::string("\"") + kind + "\":{\"file_id\":\"" + id + "\",\"file_size\":3000}"; };
    const std::string p = page({update(1, "7", kOct18, file("BEFORE")), update(2, "7", kOct18, file("AFTER"))});
    TEST_ASSERT_EQUAL_INT(2, a.captureInboundPage(p.data(), p.size(), {0, 0}));
    uint8_t buf[4096];
    uint32_t ms = 0;
    const std::function<uint32_t()> now = [&ms] { return ms += 1; };
    TEST_ASSERT_EQUAL_MESSAGE((int)Step::Done, (int)a.downloadStep(src, buf, sizeof buf, 60000, now, [] { return false; }), kind);
    const auto kept = card.files;
    allowed = false;
    TEST_ASSERT_EQUAL_MESSAGE((int)Step::Failed, (int)a.downloadStep(src, buf, sizeof buf, 60000, now, [] { return false; }), kind);
    drain(a, src);
    TEST_ASSERT_EQUAL_MESSAGE(1, src.opens, kind);   // BEFORE alone
    TEST_ASSERT_EQUAL_MESSAGE(kept.size(), card.files.size(), kind);
    size_t media = 0;
    for (const auto& kv : kept) {
      TEST_ASSERT_TRUE_MESSAGE(card.files.count(kv.first) > 0, kv.first.c_str());
      media += kv.second == src.files["BEFORE"];
    }
    TEST_ASSERT_EQUAL_MESSAGE(1, media, kind);
  }
}

// Lane E2-SML3 N16: while nobody is allowed at all nothing is fetched and nothing is given up. The list may only have read
// as empty at the start: once it is there again the files come. When the owner did empty it, the next list decides.
static void test_an_empty_list_leaves_the_waiting_files_waiting() {
  for (const bool restart : {true, false})
    for (const bool back : {true, false}) {
      const std::string what = std::string(restart ? "a start that read no list, " : "the owner removed the last chat, ") + (back ? "the same list again" : "another chat");
      Card card;
      std::set<std::string> list = {"7"};
      const auto wire = [&list](Archive& a) {
        a.setTrust([&list](const std::string& c) { return list.count(c) ? Trust::Allowed : Trust::Stranger; });
        a.setNobodyAllowed([&list] { return list.empty(); });
      };
      std::unique_ptr<Archive> a(new Archive(card));
      wire(*a);
      TgSource src;
      src.files["P"] = src.files["Q"] = fakes::bytes(9000, 1);
      const std::string p = page({update(1, "7", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":9,\"height\":9}]"),
                                  update(2, "7", kOct18, "\"photo\":[{\"file_id\":\"Q\",\"width\":9,\"height\":9}]")});
      TEST_ASSERT_EQUAL_INT(2, a->captureInboundPage(p.data(), p.size(), {0, 0}));
      list.clear();
      if (restart) {
        a.reset(new Archive(card));
        wire(*a);
        TEST_ASSERT_EQUAL_INT(2, a->resumePending());
      }
      const auto before = card.files;
      drain(*a, src);
      TEST_ASSERT_EQUAL_MESSAGE(0, src.opens, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(2, a->pending(), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(before == card.files, what.c_str());   // no line says they were given up
      list = {back ? "7" : "9"};
      drain(*a, src);
      TEST_ASSERT_EQUAL_MESSAGE(0, a->pending(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(back ? 2 : 0, src.opens, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(back ? 1 : 0, (int)card.files.count("/mem/tg/7/2026-10-18/1.jpg"), what.c_str());
    }
}

// Strangers rotating through 40 chat ids (several accounts, or the bot added to
// groups) never get past the global budget or the chat-directory cap, and the
// owner's chat is untouched, both while the flood runs and under storage pressure.
static void test_stranger_rotation_holds_the_global_budget() {
  Card card;
  Archive a(card);
  a.setTrust([](const std::string& c) { return c == "9" ? Trust::Allowed : Trust::Stranger; });
  for (int d = 1; d <= 3; ++d) {   // the owner's history
    char day[16];
    std::snprintf(day, sizeof day, "2026-10-%02d", 14 + d);
    card.mkdirs(dayDirPath("9", day));
    card.files[dayDirPath("9", day) + "/1.json"] = std::string(500, 'o');
  }
  long long id = 5000;
  for (int round = 0; round < 30; ++round)
    for (int c = 0; c < 40; ++c) {
      const std::string p = page({update(++id, std::to_string(7000 + c), kOct18, text("spam spam spam"))});
      a.captureInboundPage(p.data(), p.size(), {0, 0});
    }
  size_t strangerRaw = 0, strangerBytes = 0, strangerDirs = 0;
  for (const std::string& chat : listChats(card)) {
    if (chat == "9") continue;
    if (chat != "0") ++strangerDirs;
    for (const auto& kv : card.files)
      if (kv.first.compare(0, chatDirPath(chat).size() + 1, chatDirPath(chat) + "/") == 0 &&
          fakes::endsWith(kv.first, ".json")) {
        ++strangerRaw;
        strangerBytes += kv.second.size();
      }
  }
  TEST_ASSERT_TRUE(strangerRaw <= kStrangerDayUpdates);
  TEST_ASSERT_TRUE(strangerBytes <= kStrangerDayBytes);
  TEST_ASSERT_TRUE(strangerDirs <= kStrangerChatsMax);
  TEST_ASSERT_TRUE(a.stats().strangerSkipped >= 30u * 40u - kStrangerDayUpdates);
  // Chats past the directory cap got one explicit row each in "0", inside the budget.
  bool overflowRow = false;
  for (const auto& l : card.lines(idx("0", "2026-10-18")))
    overflowRow |= l.find("not archived: stranger limit") != std::string::npos;
  TEST_ASSERT_TRUE(overflowRow);
  // The owner still writes freely today.
  const std::string mine = page({update(++id, "9", kOct18, text("still here"))});
  TEST_ASSERT_EQUAL_INT(1, a.captureInboundPage(mine.data(), mine.size(), {0, 0}));
  // Under pressure, every stranger day goes before any of the owner's days.
  const uint64_t total = 16ull << 30;
  PressureOutcome o = a.pressurePass(lowWater(total) - 1, total);
  TEST_ASSERT_TRUE(o.removedDays > 0);
  for (const std::string& chat : listChats(card)) TEST_ASSERT_EQUAL_STRING("9", chat.c_str());
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/" + std::to_string(id) + ".json"));
}

// A restart mid-day resumes the day's stranger budget from the card.
static void test_stranger_budget_survives_a_restart() {
  Card card;
  auto trust = [](const std::string& c) { return c == "9" ? Trust::Allowed : Trust::Stranger; };
  long long id = 1;
  {
    Archive a(card);
    a.setTrust(trust);
    for (int c = 0; c < 10; ++c)
      for (int k = 0; k < 20; ++k) {   // 200 updates: the global budget, spent
        const std::string p = page({update(id++, std::to_string(300 + c), kOct18, text("x"))});
        a.captureInboundPage(p.data(), p.size(), {0, 0});
      }
  }
  // Records that are not stranger updates never count against the budget.
  card.files[dayDirPath("300", "2026-10-18") + "/o1.json"] = "{}";
  card.files[dayDirPath("300", "2026-10-18") + "/r0123456789abcdef.json"] = "{}";
  Archive b(card);   // the restart
  b.setTrust(trust);
  const size_t before = card.files.size();
  const std::string more = page({update(id++, "301", kOct18, text("again"))});
  TEST_ASSERT_EQUAL_INT(0, b.captureInboundPage(more.data(), more.size(), {0, 0}));
  TEST_ASSERT_EQUAL_size_t(before, card.files.size());
  TEST_ASSERT_EQUAL_UINT32(1, b.stats().strangerSkipped);
}

// A replayed page never charges or records an over-the-limit update twice.
static void test_stranger_overflow_replay_is_not_charged_twice() {
  Card card;
  Archive a(card);
  a.setTrust([](const std::string&) { return Trust::Stranger; });
  long long id = 1;
  for (int c = 0; c < (int)kStrangerChatsMax; ++c) {   // fill the folder cap
    const std::string p = page({update(id++, std::to_string(100 + c), kOct18, text("x"))});
    a.captureInboundPage(p.data(), p.size(), {0, 0});
  }
  const std::string over = page({update(id++, "999", kOct18, text("over"))});
  a.captureInboundPage(over.data(), over.size(), {0, 0});
  TEST_ASSERT_EQUAL_size_t(1, card.lines(idx("0", "2026-10-18")).size());
  for (int r = 0; r < 3; ++r) a.captureInboundPage(over.data(), over.size(), {0, 0});
  TEST_ASSERT_EQUAL_size_t(1, card.lines(idx("0", "2026-10-18")).size());
  TEST_ASSERT_EQUAL_UINT32(3, a.stats().dupes);
}

// A full per-chat table denies; it never forgets a counted chat to make room.
static void test_stranger_table_never_evicts() {
  Card card;
  Archive a(card);
  a.setTrust([](const std::string&) { return Trust::Stranger; });
  long long id = 1;
  for (int c = 0; c < (int)kStrangerTableMax; ++c)   // fill the table, chat 100 at its cap
    for (uint32_t k = 0; k < (c == 0 ? kStrangerDailyCap : 1u); ++k) {
      const std::string p = page({update(id++, std::to_string(100 + c), kOct18, text("x"))});
      a.captureInboundPage(p.data(), p.size(), {0, 0});
    }
  // Chats past the directory cap got one row each in "0".
  TEST_ASSERT_EQUAL_size_t(kStrangerTableMax - kStrangerChatsMax, card.lines(idx("0", "2026-10-18")).size());
  const size_t before = card.files.size();
  const std::string extra = page({update(id++, "999", kOct18, text("new"))});
  TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(extra.data(), extra.size(), {0, 0}));
  const std::string again = page({update(id++, "100", kOct18, text("more"))});
  TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(again.data(), again.size(), {0, 0}));
  TEST_ASSERT_EQUAL_size_t(before, card.files.size());   // denied: nothing written at all
  TEST_ASSERT_EQUAL_size_t(kStrangerTableMax - kStrangerChatsMax, card.lines(idx("0", "2026-10-18")).size());
  TEST_ASSERT_EQUAL_size_t(kStrangerDailyCap, card.lines(idx("100", "2026-10-18")).size());
  // The next day starts fresh budgets for a chat that has its directory.
  const std::string tomorrow = page({update(id++, "100", kOct18 + 86400, text("hello"))});
  TEST_ASSERT_EQUAL_INT(1, a.captureInboundPage(tomorrow.data(), tomorrow.size(), {0, 0}));
}

// ---- naming property: no collision over bursts, reboots and clock jumps ---------

struct NamingRun {
  Card card;
  Card src;
  std::unique_ptr<Archive> a;
  std::map<long long, std::string> updates;   // an id always carries the same JSON
  size_t outOk = 0;
  std::mt19937 rng;
  explicit NamingRun(uint32_t seed) : a(new Archive(card)), rng(seed) {
    src.mkdirs("/mem/files");
    src.files["/mem/files/pic.jpg"] = fakes::bytes(500, seed);
  }
  int64_t clock() {
    static const int64_t days[] = {kOct18 - 86400, kOct18, kOct18 + 86400, 0, 999};
    return days[rng() % 5];   // jumps back and forth, or unset
  }
  void inbound(int op) {
    std::vector<std::string> ups;
    const int n = 1 + (int)(rng() % 10);
    for (int i = 0; i < n; ++i) {
      const long long id = 1 + (long long)(rng() % 60);
      if (!updates.count(id)) updates[id] = update(id, (rng() % 2) ? "7" : "-8", clock(), text("m"));
      ups.push_back(updates[id]);
    }
    const std::string p = page(ups);
    a->captureInboundPage(p.data(), p.size(), {0, (uint32_t)op * 1000});
  }
  void outText(int op) {
    if (a->captureOutText((rng() % 2) ? "7" : "-8", "reply", "reply", {clock(), (uint32_t)op * 1000})) ++outOk;
  }
  void outMedia(int op) {
    OutMedia om{"7", "photo", "/mem/files/pic.jpg", "c", "media"};
    if (a->captureOutMedia(om, src, {clock(), (uint32_t)op * 1000})) ++outOk;
  }
  void step(int op) {
    const int kind = (int)(rng() % 10);
    if (kind < 4) inbound(op);
    else if (kind < 7) outText(op);
    else if (kind < 9) outMedia(op);
    else a.reset(new Archive(card));   // reboot: no RAM state survives
  }
};

static void test_naming_property_no_collisions() {
  for (uint32_t seed = 1; seed <= 12; ++seed) {
    NamingRun run(seed);
    for (int op = 0; op < 250; ++op) run.step(op);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, run.card.violations, "a finished file was overwritten");
    size_t outRaw = 0, inRaw = 0, outRows = 0;
    for (const auto& kv : run.card.files) {
      const std::string name = kv.first.substr(kv.first.find_last_of('/') + 1);
      const bool json = fakes::endsWith(name, ".json");
      outRaw += json && name[0] == 'o';
      inRaw += json && name[0] != 'o';
      if (!fakes::endsWith(name, "index.jsonl")) continue;
      for (const auto& l : run.card.lines(kv.first)) outRows += l.find("\"dir\":\"out\"") != std::string::npos;
    }
    TEST_ASSERT_EQUAL_UINT64(run.outOk, outRaw);
    TEST_ASSERT_EQUAL_UINT64(run.outOk, outRows);
    TEST_ASSERT_EQUAL_UINT64(run.updates.size(), inRaw);   // one raw file per distinct update
  }
}

// ---- streamed download property --------------------------------------------------

static void captureOneMedia(Archive& a, long long id, const std::string& fileId, uint64_t size) {
  char body[200];
  std::snprintf(body, sizeof body, "\"document\":{\"file_id\":\"%s\",\"file_name\":\"f.bin\",\"file_size\":%llu}",
                fileId.c_str(), (unsigned long long)size);
  const std::string p = page({update(id, "9", kOct18, body)});
  a.captureInboundPage(p.data(), p.size(), {0, 0});
}

static void test_streamed_download_any_size_up_to_the_limit() {
  std::mt19937 rng(3);
  std::vector<size_t> sizes = {1, 4095, 4096, 4097, (size_t)kMaxFileBytes};
  for (int i = 0; i < 12; ++i) sizes.push_back(1 + rng() % (512 * 1024));
  long long id = 1000;
  for (size_t sz : sizes) {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["D"] = fakes::bytes(sz, (uint32_t)sz);
    captureOneMedia(a, ++id, "D", sz);
    const size_t cap = 512 + rng() % 8192;
    TEST_ASSERT_TRUE(step(a, src, 0xFFFFFFFFu, cap) == Step::Done);
    const std::string f = "/mem/tg/9/2026-10-18/" + std::to_string(id) + ".bin";
    TEST_ASSERT_TRUE(card.files.count(f));
    TEST_ASSERT_TRUE(card.files[f] == src.files["D"]);
    TEST_ASSERT_TRUE(card.maxWriteLen <= cap);   // written in slices, never whole
    TEST_ASSERT_FALSE(card.files.count(f + ".part"));
    JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
    TEST_ASSERT_EQUAL_STRING("ok", ev["st"] | "");
    TEST_ASSERT_EQUAL_UINT64(sz, ev["bytes"] | 0ull);
  }
}

static void test_over_the_limit_is_not_archived() {
  // Reported over the limit: the row says so up front and nothing is fetched.
  {
    Card card;
    Archive a(card);
    captureOneMedia(a, 1, "BIG", kMaxFileBytes + 1);
    TEST_ASSERT_EQUAL_UINT32(0, a.pending());
    JsonDocument r = parseLine(card.lines(idx("9", "2026-10-18"))[0]);
    TEST_ASSERT_EQUAL_STRING("not archived: too large", r["st"] | "");
  }
  // Size not reported, the stream runs past the limit: stopped, no .part kept.
  {
    Card card;
    Archive a(card);
    TgSource src;
    src.reportTotal = false;
    src.files["BIG"] = std::string((size_t)kMaxFileBytes + 10, 'x');
    captureOneMedia(a, 2, "BIG", 0);
    TEST_ASSERT_TRUE(step(a, src) == Step::Failed);
    TEST_ASSERT_EQUAL_size_t(0, card.countUnder("/mem/tg/9/2026-10-18/2.bin"));
    JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
    TEST_ASSERT_EQUAL_STRING("not archived: too large", ev["st"] | "");
  }
}

static void test_write_failure_mid_way_leaves_part_and_incomplete_row() {
  std::mt19937 rng(11);
  for (int trial = 0; trial < 20; ++trial) {
    Card card;
    Archive a(card);
    TgSource src;
    const size_t sz = 1000 + rng() % 200000;
    const size_t failAt = 1 + rng() % (sz - 1);
    src.files["D"] = fakes::bytes(sz, (uint32_t)trial);
    captureOneMedia(a, 7, "D", sz);
    card.failWrite = [&](const std::string& p, size_t off, size_t len) {
      return fakes::endsWith(p, ".part") && off + len > failAt;
    };
    TEST_ASSERT_TRUE(step(a, src) == Step::Incomplete);
    const std::string part = "/mem/tg/9/2026-10-18/7.bin.part";
    TEST_ASSERT_TRUE(card.files.count(part));
    TEST_ASSERT_TRUE(card.files[part].size() <= failAt);
    TEST_ASSERT_FALSE(card.files.count("/mem/tg/9/2026-10-18/7.bin"));
    JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
    TEST_ASSERT_EQUAL_STRING("incomplete", ev["st"] | "");
    TEST_ASSERT_EQUAL_UINT64(card.files[part].size(), ev["bytes"] | 0ull);
    TEST_ASSERT_EQUAL_UINT32(1, a.pending());   // tried again later, from the .part
    TEST_ASSERT_EQUAL_UINT32(1, a.stats().mediaIncomplete);
  }
}

// An incomplete attempt (the card refused a write or the rename) is tried again from
// the bytes already on the card, at most kMaxTries times in all: a card that recovers
// gets the whole file, one that keeps failing stops with kMaxTries status lines, and
// a restart counts the lines already written instead of starting over.
static void test_incomplete_is_retried_within_its_tries() {
  // The card recovers after the first refusal: the retry resumes and completes.
  {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["D"] = fakes::bytes(120000, 21);
    captureOneMedia(a, 80, "D", 120000);
    int fails = 1;
    card.failWrite = [&](const std::string& p, size_t off, size_t) {
      return fakes::endsWith(p, ".part") && off > 30000 && fails-- > 0;
    };
    TEST_ASSERT_TRUE(step(a, src) == Step::Incomplete);
    TEST_ASSERT_TRUE(step(a, src) == Step::Done);
    TEST_ASSERT_TRUE(src.lastResumeAsk > 0);   // resumed from the .part, not fetched again
    TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/80.bin"] == src.files["D"]);
    JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
    TEST_ASSERT_EQUAL_STRING("ok", ev["st"] | "");
  }
  // A rename that fails once: the next try finds the whole .part and only renames it.
  {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["D"] = fakes::bytes(5000, 22);
    captureOneMedia(a, 81, "D", 5000);
    card.failRenameOnce = true;
    TEST_ASSERT_TRUE(step(a, src) == Step::Incomplete);
    TEST_ASSERT_TRUE(step(a, src) == Step::Done);
    TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/81.bin"] == src.files["D"]);
  }
  // A card that keeps refusing: kMaxTries attempts, each with its line, then it stops.
  {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["D"] = fakes::bytes(50000, 23);
    captureOneMedia(a, 82, "D", 50000);
    card.failWrite = [&](const std::string& p, size_t off, size_t) {
      return fakes::endsWith(p, ".part") && off > 10000;
    };
    int steps = 0;
    while (a.pending() && steps < 50) {
      TEST_ASSERT_TRUE(step(a, src) == Step::Incomplete);
      ++steps;
    }
    TEST_ASSERT_EQUAL_INT(kMaxTries, steps);
    int lines = 0;
    for (const auto& l : card.lines(idx("9", "2026-10-18"))) lines += l.find("\"incomplete\"") != std::string::npos;
    TEST_ASSERT_EQUAL_INT(kMaxTries, lines);
    TEST_ASSERT_EQUAL_UINT32(kMaxTries, a.stats().mediaIncomplete);
    // A restart does not hand out fresh tries.
    Archive b(card);
    TEST_ASSERT_EQUAL_INT(0, b.resumePending());
  }
  // Interrupted by a restart after one refusal: the resume pass queues it again, with
  // the tries it has left, and a healthy card then completes it.
  {
    Card card;
    TgSource src;
    src.files["D"] = fakes::bytes(40000, 24);
    {
      Archive a(card);
      captureOneMedia(a, 83, "D", 40000);
      card.failWrite = [&](const std::string& p, size_t off, size_t) {
        return fakes::endsWith(p, ".part") && off > 8000;
      };
      TEST_ASSERT_TRUE(step(a, src) == Step::Incomplete);
    }
    card.failWrite = nullptr;
    Archive b(card);
    TEST_ASSERT_EQUAL_INT(1, b.resumePending());
    drain(b, src);
    TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/83.bin"] == src.files["D"]);
  }
}

static void test_budget_stops_and_resumes_where_it_left_off() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["D"] = fakes::bytes(300000, 5);
  captureOneMedia(a, 8, "D", 300000);
  g_ms = 0;
  // Every read advances the fake clock past the budget: one slice per step.
  int steps = 0;
  Step s;
  do {
    static std::vector<uint8_t> buf(4096);
    s = a.downloadStep(src, buf.data(), buf.size(), 10, [] { return g_ms += 20; }, [] { return false; });
    ++steps;
  } while (s == Step::Partial && steps < 1000);
  TEST_ASSERT_TRUE(s == Step::Done);
  TEST_ASSERT_TRUE(steps > 10);
  TEST_ASSERT_TRUE(src.lastResumeAsk > 0);
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/8.bin"] == src.files["D"]);
}

static void test_a_transfer_paused_at_the_very_end_completes() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["D"] = fakes::bytes(4096, 9);
  captureOneMedia(a, 19, "D", 4096);
  static std::vector<uint8_t> buf(4096);
  // One slice carries the whole file and the budget trips before the end is seen.
  src.rng.seed(1);
  Step s = a.downloadStep(src, buf.data(), buf.size(), 0, [] { return g_ms += 20; }, [] { return false; });
  if (s == Step::Partial) s = step(a, src);   // resumes at the full size: nothing left
  TEST_ASSERT_TRUE(s == Step::Done);
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/19.bin"] == src.files["D"]);
}

static void test_a_server_that_ignores_resume_gets_a_whole_fetch() {
  Card card;
  Archive a(card);
  TgSource src;
  src.supportsResume = false;
  src.files["D"] = fakes::bytes(200000, 6);
  captureOneMedia(a, 9, "D", 200000);
  static std::vector<uint8_t> buf(4096);
  TEST_ASSERT_TRUE(a.downloadStep(src, buf.data(), buf.size(), 10, [] { return g_ms += 20; },
                                  [] { return false; }) == Step::Partial);
  // The resume is ignored: the next step starts over and is not cut by the budget.
  TEST_ASSERT_TRUE(a.downloadStep(src, buf.data(), buf.size(), 10, [] { return g_ms += 20; },
                                  [] { return false; }) == Step::Done);
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/9.bin"] == src.files["D"]);
}

static void test_source_errors_retry_then_fail_with_a_row() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["D"] = fakes::bytes(50000, 8);
  captureOneMedia(a, 10, "D", 50000);
  src.failAtByte = 20000;   // cut once; the retry resumes and finishes
  TEST_ASSERT_TRUE(step(a, src) == Step::Retry);
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/10.bin.part"));
  TEST_ASSERT_TRUE(step(a, src) == Step::Done);
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/10.bin"] == src.files["D"]);
  // A file that keeps failing ends with an explicit row.
  captureOneMedia(a, 11, "E", 10);
  src.failOpens = 100;
  Step s = Step::Retry;
  for (int i = 0; i < 10 && s == Step::Retry; ++i) s = step(a, src);
  TEST_ASSERT_TRUE(s == Step::Failed);
  JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("failed", ev["st"] | "");
  // A file Telegram no longer has fails at once.
  captureOneMedia(a, 12, "GONE", 10);
  src.failOpens = 0;
  src.gone.insert("GONE");
  TEST_ASSERT_TRUE(step(a, src) == Step::Failed);
}

// Lane E2-SML5 (list item 58): the Telegram task comes by every 2.5 s, and with Telegram unreachable it tried a download each time.
// The pause between two tries grows, to five minutes at the most: an hour without Telegram costs nine photos few tries and not one
// file. Once Telegram gives something again (a file, a new message) nothing waits any more.
struct Visits {
  Archive& a;
  TgSource& src;
  std::vector<uint32_t> tries;   // when each was, in s
  void go(uint32_t seconds) {
    for (const uint32_t end = g_ms + seconds * 1000; (int32_t)(end - g_ms) > 0; g_ms += 2500)
      if (a.pending() && !a.resting(g_ms)) {
        tries.push_back(g_ms / 1000);
        step(a, src);
      }
  }
};
static void test_sml5_the_pause_grows_while_telegram_is_unreachable() {
  for (const uint32_t start : {1000u, 0xFFFFFFFFu - 60000}) {   // the clock's wrap too
    Card card;
    Archive a(card);
    TgSource src;
    for (int i = 0; i < 9; ++i) {
      const std::string id = "P" + std::to_string(i);
      src.files[id] = fakes::bytes(1000, (uint8_t)i);
      captureOneMedia(a, 100 + i, id.c_str(), 1000);
    }
    g_ms = start;
    Visits v{a, src, {}};
    src.failOpens = 1000;
    v.go(35);
    TEST_ASSERT_TRUE_MESSAGE(v.tries.size() <= 3, (std::to_string(v.tries.size()) + " tries in 35 s").c_str());
    v.go(3600 - 35);
    TEST_ASSERT_TRUE_MESSAGE(v.tries.size() <= 20, (std::to_string(v.tries.size()) + " tries in an hour").c_str());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, a.stats().mediaFailed, "an outage costs no file");
    src.failOpens = 0;
    v.go(305);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(9, a.stats().mediaOk, "it is back: the next try within five minutes, the others at once");

    captureOneMedia(a, 120, "Q", 1000);
    src.files["Q"] = fakes::bytes(1000, 1);
    src.failOpens = 1;
    v.tries.clear();
    v.go(3);
    TEST_ASSERT_TRUE_MESSAGE(a.resting(g_ms), "one fault: a short pause");
    captureOneMedia(a, 121, "R", 1000);
    src.files["R"] = fakes::bytes(1000, 2);
    TEST_ASSERT_FALSE_MESSAGE(a.resting(g_ms), "a message came: Telegram is there");
    v.go(5);
    TEST_ASSERT_EQUAL_UINT32(11, a.stats().mediaOk);
  }
}

static void test_resume_pass_after_a_reboot() {
  Card card;
  {
    Archive a(card);
    captureOneMedia(a, 30, "R1", 100);
    captureOneMedia(a, 31, "R2", 100);
    TEST_ASSERT_EQUAL_UINT32(2, a.pending());
  }   // reboot before any download
  Archive b(card);
  TEST_ASSERT_EQUAL_UINT32(0, b.pending());
  TEST_ASSERT_EQUAL_INT(2, b.resumePending());
  TgSource src;
  src.files["R1"] = fakes::bytes(100, 1);
  src.files["R2"] = fakes::bytes(100, 2);
  drain(b, src);
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/30.bin"));
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/31.bin"));
  // Finished items are not queued again.
  Archive c(card);
  TEST_ASSERT_EQUAL_INT(0, c.resumePending());
}

static void test_queue_overflow_is_never_a_loss() {
  Card card;
  Archive a(card);
  TgSource src;
  const int n = (int)kMaxJobs + 20;
  for (int i = 0; i < n; ++i) {
    src.files["Q" + std::to_string(i)] = fakes::bytes(10, (uint32_t)i);
    captureOneMedia(a, 2000 + i, "Q" + std::to_string(i), 10);
  }
  TEST_ASSERT_EQUAL_UINT32(kMaxJobs + 1, a.pending());   // the queue, plus the overflow mark
  drain(a, src);
  TEST_ASSERT_EQUAL_UINT32(0, a.pending());
  for (int i = 0; i < n; ++i)
    TEST_ASSERT_TRUE(card.files.count("/mem/tg/9/2026-10-18/" + std::to_string(2000 + i) + ".bin"));
}

// ---- outbound ------------------------------------------------------------------

static void test_outbound_text_is_archived_whole_before_splitting() {
  Card card;
  Archive a(card);
  const std::string longReply(9000, 'r');   // send() splits this into 3 parts later
  TEST_ASSERT_TRUE(a.captureOutText("6098", longReply, "reply", {kOct18, 0}));
  const std::string raw = card.files["/mem/tg/6098/2026-10-18/o1.json"];
  JsonDocument d = parseLine(raw);
  TEST_ASSERT_TRUE(d["out"] | false);
  TEST_ASSERT_EQUAL_INT64(6098, d["chat"]["id"] | 0ll);
  TEST_ASSERT_EQUAL_size_t(9000, std::string(d["text"] | "").size());
  JsonDocument r = parseLine(card.lines(idx("6098", "2026-10-18"))[0]);
  TEST_ASSERT_EQUAL_STRING("out", r["dir"] | "");
  TEST_ASSERT_EQUAL_INT(1, r["s"] | 0);
  TEST_ASSERT_EQUAL_STRING("reply", r["origin"] | "");
  // Pseudo-chats are not Telegram.
  TEST_ASSERT_FALSE(a.captureOutText("web", "x", "reply", {kOct18, 0}));
  TEST_ASSERT_FALSE(a.captureOutText("serial", "x", "reply", {kOct18, 0}));
  TEST_ASSERT_FALSE(a.captureOutText("voice", "x", "reply", {kOct18, 0}));
}

static void test_outbound_day_without_a_clock_uses_server_time() {
  Card card;
  Archive a(card);
  // No clock and nothing heard from Telegram yet: undated, still collision-free.
  TEST_ASSERT_TRUE(a.captureOutText("5", "a", "notice", {0, 1000}));
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/5/undated/o1.json"));
  // After an inbound update the server's date dates the outbound items.
  const std::string p = page({update(1, "5", kOct18, text("hi"))});
  a.captureInboundPage(p.data(), p.size(), {0, 2000});
  TEST_ASSERT_TRUE(a.captureOutText("5", "b", "reply", {0, 5000}));
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/5/2026-10-18/o1.json"));
}

static void test_outbound_media_is_copied() {
  Card card;
  Archive a(card);
  Card lfs;
  lfs.mkdirs("/audio");
  lfs.files["/audio/reply.ogg"] = fakes::bytes(70000, 4);
  OutMedia om{"5", "voice", "/audio/reply.ogg", "", "voice"};
  TEST_ASSERT_TRUE(a.captureOutMedia(om, lfs, {kOct18, 0}));
  TEST_ASSERT_TRUE(card.files["/mem/tg/5/2026-10-18/o1.ogg"] == lfs.files["/audio/reply.ogg"]);
  JsonDocument r = parseLine(card.lines(idx("5", "2026-10-18"))[0]);
  TEST_ASSERT_EQUAL_STRING("voice", r["kind"] | "");
  TEST_ASSERT_EQUAL_STRING("o1.ogg", r["file"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", r["st"] | "");
  // A source that vanished: an incomplete row, never a crash.
  OutMedia gone{"5", "document", "/audio/missing.pdf", "", "files.send"};
  TEST_ASSERT_FALSE(a.captureOutMedia(gone, lfs, {kOct18, 0}));
  JsonDocument r2 = parseLine(card.lines(idx("5", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("incomplete", r2["st"] | "");
}

// ---- storage pressure ---------------------------------------------------------

static std::vector<DayUsage> randomDays(std::mt19937& rng) {
  std::vector<DayUsage> days;
  const int n = 1 + (int)(rng() % 30);
  for (int i = 0; i < n; ++i) {
    DayUsage u;
    u.chat = (rng() % 2) ? "1" : "2";
    char d[16];
    std::snprintf(d, sizeof d, "2026-%02d-%02d", 1 + (int)(rng() % 12), 1 + (int)(rng() % 28));
    u.day = (rng() % 15 == 0) ? "undated" : d;
    u.bytes = (uint64_t)(rng() % 400) << 20;
    u.stranger = rng() % 3 == 0;
    days.push_back(u);
  }
  return days;
}

// The removal order: every stranger day before any owner day, oldest first within
// each group, never the newest owner day. Returns the bytes the plan frees.
static uint64_t checkOrder(const std::vector<DayUsage>& days, const PressurePlan& p) {
  std::string newestOwner;
  size_t strangers = 0, strangersRemoved = 0;
  for (const auto& u : days) {
    strangers += u.stranger;
    if (!u.stranger && u.day != "undated" && u.day > newestOwner) newestOwner = u.day;
  }
  uint64_t freed = 0;
  std::string lastRemoved;
  bool ownerSeen = false;
  for (size_t i : p.remove) {
    if (!days[i].stranger && !ownerSeen) lastRemoved.clear();
    TEST_ASSERT_FALSE(days[i].stranger && ownerSeen);
    ownerSeen |= !days[i].stranger;
    strangersRemoved += days[i].stranger;
    TEST_ASSERT_TRUE(days[i].stranger || days[i].day != newestOwner);
    const std::string key = days[i].day == "undated" ? "" : days[i].day;
    TEST_ASSERT_TRUE(key >= lastRemoved);
    lastRemoved = key;
    freed += days[i].bytes;
  }
  if (ownerSeen) TEST_ASSERT_EQUAL_size_t(strangers, strangersRemoved);
  return freed;
}

static void test_pressure_plan_property() {
  std::mt19937 rng(21);
  const uint64_t total = 16ull << 30;
  for (int trial = 0; trial < 200; ++trial) {
    const std::vector<DayUsage> days = randomDays(rng);
    const uint64_t freeB = (uint64_t)(rng() % 2000) << 20;
    PressurePlan p = planPressure(days, freeB, total);
    if (freeB >= lowWater(total)) {
      TEST_ASSERT_FALSE(p.triggered);
      continue;
    }
    TEST_ASSERT_TRUE(p.triggered);
    const uint64_t freed = checkOrder(days, p);
    TEST_ASSERT_EQUAL_UINT64(freed, p.freed);
    // It stops as soon as the target is met: dropping the last removal falls short.
    if (!p.remove.empty())
      TEST_ASSERT_TRUE(freeB + freed - days[p.remove.back()].bytes < targetFree(total));
  }
  // Every allowlisted chat keeps its own newest day, even a quiet one.
  std::vector<DayUsage> two = {{"1", "2026-10-01", 1ull << 30, false}, {"1", "2026-10-02", 1ull << 30, false},
                               {"2", "2026-09-01", 1ull << 30, false}, {"2", "2026-09-02", 1ull << 30, false}};
  PressurePlan keep = planPressure(two, 0, total);
  for (size_t i : keep.remove) TEST_ASSERT_TRUE(two[i].day == "2026-10-01" || two[i].day == "2026-09-01");
  // A small card is not always "low": the floor scales down with it.
  TEST_ASSERT_TRUE(lowWater(512ull << 20) < (128ull << 20));
}

static void test_pressure_pass_keeps_newest_and_tells_the_owner_once() {
  Card card;
  Archive a(card);
  for (int d = 1; d <= 5; ++d) {
    char day[16];
    std::snprintf(day, sizeof day, "2026-10-%02d", d);
    card.mkdirs(dayDirPath("5", day));
    card.files[dayDirPath("5", day) + "/1.json"] = std::string(1000, 'x');
  }
  const uint64_t total = 10000ull << 20;
  const uint64_t low = lowWater(total);
  PressureOutcome o = a.pressurePass(low - 1, total);
  TEST_ASSERT_TRUE(o.triggered);
  TEST_ASSERT_TRUE(o.tellOwner);
  TEST_ASSERT_EQUAL_UINT32(4, o.removedDays);   // tiny days: all but the newest go
  TEST_ASSERT_TRUE(card.files.count("/mem/tg/5/2026-10-05/1.json"));
  TEST_ASSERT_EQUAL_STRING("2026-10-05", o.keptFrom.c_str());
  // Still low, but already told this episode.
  PressureOutcome o2 = a.pressurePass(low - 1, total);
  TEST_ASSERT_FALSE(o2.tellOwner);
  // Space recovered: the episode ends; the next one tells again.
  a.pressurePass(targetFree(total), total);
  card.mkdirs(dayDirPath("5", "2026-10-06"));
  card.files[dayDirPath("5", "2026-10-06") + "/2.json"] = "y";
  PressureOutcome o3 = a.pressurePass(low - 1, total);
  TEST_ASSERT_TRUE(o3.tellOwner);
  // A day with a transfer in flight waits for a later pass.
  Card c3;
  Archive d3(c3);
  for (const char* day : {"2026-10-01", "2026-10-02", "2026-10-03"}) c3.mkdirs(dayDirPath("5", day));
  c3.files[dayDirPath("5", "2026-10-01") + "/7.jpg.part"] = "half";
  c3.files[dayDirPath("5", "2026-10-02") + "/8.json"] = "x";
  c3.files[dayDirPath("5", "2026-10-03") + "/9.json"] = "y";
  d3.pressurePass(low - 1, total);
  TEST_ASSERT_TRUE(c3.files.count(dayDirPath("5", "2026-10-01") + "/7.jpg.part"));
  TEST_ASSERT_FALSE(c3.files.count(dayDirPath("5", "2026-10-02") + "/8.json"));
  // Above the low-water mark nothing is touched.
  Card c2;
  Archive b(c2);
  c2.mkdirs(dayDirPath("5", "2026-10-01"));
  c2.files[dayDirPath("5", "2026-10-01") + "/1.json"] = "x";
  TEST_ASSERT_FALSE(b.pressurePass(low, total).triggered);
  TEST_ASSERT_TRUE(c2.files.count(dayDirPath("5", "2026-10-01") + "/1.json"));
}

// ---- retention exemption --------------------------------------------------------

// The episodic retention pass, over the same card holding an archive: it prunes its
// day-streams and unreferenced blobs and deletes nothing under /mem/tg.
struct EpiCard : nimbus::orch::EpiFs {
  Card& c;
  std::vector<std::string> removed;
  explicit EpiCard(Card& card) : c(card) {}
  long append(const std::string& p, const std::string& b) override {
    std::string& f = c.files[p];
    const long off = (long)f.size();
    f += b;
    return off;
  }
  std::string readAll(const std::string& p) const override {
    auto it = c.files.find(p);
    return it == c.files.end() ? "" : it->second;
  }
  std::string readRange(const std::string& p, long off, long len) const override {
    auto it = c.files.find(p);
    if (it == c.files.end() || off < 0 || (size_t)(off + len) > it->second.size()) return "";
    return it->second.substr((size_t)off, (size_t)len);
  }
  long size(const std::string& p) const override {
    auto it = c.files.find(p);
    return it == c.files.end() ? 0 : (long)it->second.size();
  }
  std::vector<std::string> list(const std::string& dir) const override {
    std::vector<std::string> out;
    for (const auto& e : c.list(dir))
      if (!e.dir) out.push_back(e.name);
    return out;
  }
  bool remove(const std::string& p) override {
    removed.push_back(p);
    return c.files.erase(p) > 0;
  }
  bool exists(const std::string& p) const override { return c.files.count(p) > 0; }
};

static void test_retention_pass_deletes_nothing_under_the_archive() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["P"] = fakes::bytes(500, 1);
  // An archive with old and new days, media and raw records.
  for (int i = 0; i < 40; ++i) {
    const std::string p = page({update(i + 1, "5", kOct18 - 86400LL * (i * 3),
                                       "\"photo\":[{\"file_id\":\"P\",\"width\":9,\"height\":9}]")});
    a.captureInboundPage(p.data(), p.size(), {0, 0});
  }
  drain(a, src);
  a.captureOutText("5", "old reply", "reply", {kOct18 - 86400LL * 100, 0});
  const size_t before = card.countUnder("/mem/tg/");
  // Episodic rows far older than the window, and an unreferenced blob.
  EpiCard epi(card);
  card.mkdirs("/mem/episodic");
  card.mkdirs("/mem/blobs");
  card.files["/mem/blobs/0123456789abcdef.jpg"] = "orphan";
  nimbus::orch::AppendLogEpisodicStore store(epi, "/mem/episodic", 16);
  nimbus::orch::EpisodicMessage m;
  m.id = "m00000001";
  m.sessionId = "5";
  m.tsHours = (uint32_t)((kOct18 - 86400LL * 200) / 3600);
  m.role = "user";
  m.text = "old";
  store.addMessage(m);
  // The pass the device runs (memory::pruneRetention), with no turn in flight.
  const nimbus::orch::RetentionResult res = nimbus::orch::runEpisodicRetention(
      &store, (uint32_t)(kOct18 / 86400), 30, "/mem/blobs", false);
  TEST_ASSERT_TRUE(res.status == nimbus::orch::RetentionStatus::Ran);
  const nimbus::orch::EpiPruneReport& rep = res.report;
  TEST_ASSERT_TRUE(rep.removedDayFiles.size() + rep.removedBlobs.size() > 0);   // it did run
  for (const auto& p : epi.removed) TEST_ASSERT_FALSE_MESSAGE(isArchivePath(p), p.c_str());
  TEST_ASSERT_EQUAL_size_t(before, card.countUnder("/mem/tg/"));
  // Every path the archive wrote is one the retention policy refuses to delete.
  size_t archived = 0;
  for (const auto& f : card.files) {
    if (!isArchivePath(f.first)) continue;
    ++archived;
    TEST_ASSERT_TRUE_MESSAGE(nimbus::orch::isRetentionExempt(f.first), f.first.c_str());
  }
  TEST_ASSERT_EQUAL_size_t(before, archived);
}

// ---- fresh device and an absent card ------------------------------------------------

static void test_fresh_card_without_an_archive_root() {
  Card card;
  Archive a(card);
  TEST_ASSERT_EQUAL_size_t(0, listChats(card).size());
  TEST_ASSERT_EQUAL_size_t(0, listDays(card, "5").size());
  TEST_ASSERT_EQUAL_size_t(0, readRows(card, "5", "2026-10-18", 0, 10).rows.size());
  TEST_ASSERT_EQUAL_size_t(0, mediaPage(card, "", "", MediaPageLimits()).rows.size());
  TEST_ASSERT_EQUAL_INT(0, a.resumePending());
  TEST_ASSERT_FALSE(a.pressurePass(0, 1ull << 34).triggered);
  const std::string p = page({update(1, "5", kOct18, text("first"))});
  TEST_ASSERT_EQUAL_INT(1, a.captureInboundPage(p.data(), p.size(), {0, 0}));
  TEST_ASSERT_TRUE(card.dirs.count("/mem/tg"));
}

static void test_absent_card_never_crashes() {
  Card card;
  card.dead = true;
  Archive a(card);
  TgSource src;
  src.files["P"] = "x";
  const std::string p = page({update(1, "5", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":1,\"height\":1}]")});
  TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(p.data(), p.size(), {0, 0}));
  TEST_ASSERT_FALSE(a.captureOutText("5", "x", "reply", {kOct18, 0}));
  Card lfs;
  OutMedia om{"5", "photo", "/x.jpg", "", "media"};
  TEST_ASSERT_FALSE(a.captureOutMedia(om, lfs, {kOct18, 0}));
  TEST_ASSERT_TRUE(step(a, src) == Step::Idle);
  TEST_ASSERT_EQUAL_INT(0, a.resumePending());
  TEST_ASSERT_TRUE(a.stats().writeErrors > 0);
  TEST_ASSERT_EQUAL_size_t(0, listChats(card).size());
}

// ---- reading -------------------------------------------------------------------

static void test_reading_helpers() {
  Card card;
  Archive a(card);
  TgSource src;
  for (int i = 0; i < 25; ++i) {
    src.files["M" + std::to_string(i)] = fakes::bytes(10, (uint32_t)i);
    const std::string p = page({update(i + 1, (i % 2) ? "1" : "2", kOct18 - 86400LL * (i % 3),
                                       "\"voice\":{\"file_id\":\"M" + std::to_string(i) + "\"}")});
    a.captureInboundPage(p.data(), p.size(), {0, 0});
  }
  drain(a, src);
  const auto chats = listChats(card);
  TEST_ASSERT_EQUAL_size_t(2, chats.size());
  card.mkdirs(dayDirPath("1", "undated"));
  const auto days = listDays(card, "1");
  TEST_ASSERT_EQUAL_size_t(4, days.size());
  TEST_ASSERT_EQUAL_STRING("2026-10-18", days[0].c_str());   // newest first
  TEST_ASSERT_EQUAL_STRING("undated", days[3].c_str());      // and undated last
  RowPage pg = readRows(card, "1", "2026-10-18", 0, 3);
  TEST_ASSERT_EQUAL_size_t(3, pg.rows.size());
  TEST_ASSERT_TRUE(pg.more);
  RowPage pg2 = readRows(card, "1", "2026-10-18", pg.next, 100);
  TEST_ASSERT_FALSE(pg2.more);
  TEST_ASSERT_FALSE(readRows(card, "../x", "2026-10-18", 0, 3).more);
  MediaPageLimits five;
  five.rows = 5;
  const auto media = mediaPage(card, "", "", five).rows;
  TEST_ASSERT_EQUAL_size_t(5, media.size());
  TEST_ASSERT_EQUAL_STRING("2026-10-18", media[0].day.c_str());  // the newest day first across chats
  TEST_ASSERT_EQUAL_STRING("1", media[0].chat.c_str());          // and chats by name inside that day
  for (const auto& m : media) TEST_ASSERT_TRUE(isMediaName(m.name));
  MediaPageLimits all;
  all.rows = 100;
  const auto every = mediaPage(card, "", "", all).rows;
  TEST_ASSERT_EQUAL_size_t(25, every.size());
  // Day-major: newest day first across both chats, never back to a newer day (a chat-major walk would read chat 1's
  // three days, then return to 2026-10-18 for chat 2).
  for (size_t i = 1; i < every.size(); ++i) TEST_ASSERT_TRUE(every[i - 1].day >= every[i].day);
  TEST_ASSERT_FALSE(isMediaName("index.jsonl"));
  TEST_ASSERT_FALSE(isMediaName("5.json"));
  TEST_ASSERT_FALSE(isMediaName("5.ogg.part"));
  TEST_ASSERT_TRUE(isMediaName("5.ogg"));
  TEST_ASSERT_TRUE(isMediaName("o3.jpg"));
}

// ---- lane E2-Z78: the media listing in bounded pages ---------------------------------
// The whole files listing walked every chat's day folders in one call with the card lock held (6.6 to 7.1 s on
// the classic's card for 21 folders, 0.02 s per entry in a 185-entry day). Now one call is a page: the root and
// every chat's folder of days are read whole (names only, one step each), then the day folders in capped steps,
// a pace between steps, a time budget checked between steps and a cursor the next page starts from.

namespace e2z78 {

// The fake card's clock: a step costs 2 ms, a name-only entry 1 ms, an entry read with its size 30 ms.
uint32_t g_clk = 0;

struct StepSeen {
  std::string dir;
  size_t max = 0, got = 0;
  bool sizes = false;
};

struct SlowCard : Card {
  size_t steps = 0, paces = 0, busyAt = 0, failAt = 0;
  uint32_t longestUnpaced = 0, sinceLastPace = 0;
  std::vector<StepSeen> seen;
  Step listSome(const std::string& dir, size_t skip, size_t max, uint32_t stepMs, bool sizes,
                std::vector<Entry>& out) override {
    ++steps;
    if (busyAt && steps == busyAt) return Step::Busy;
    if (failAt && steps == failAt) return Step::Error;
    const Step st = Card::listSome(dir, skip, max, stepMs, sizes, out);
    const uint32_t ms = 2 + (sizes ? 30 : 1) * (uint32_t)out.size();
    g_clk += ms;
    sinceLastPace += ms;
    longestUnpaced = std::max(longestUnpaced, sinceLastPace);
    seen.push_back({dir, max, out.size(), sizes});
    return st;
  }
};

SlowCard* g_card = nullptr;   // the card the pace counts on

MediaPageLimits limits(SlowCard& card) {
  MediaPageLimits lim;
  lim.rows = 50;
  lim.stepEntries = 16;
  lim.budgetMs = 400;
  g_card = &card;
  lim.nowMs = [] { return g_clk; };
  lim.pace = [] { ++g_card->paces; g_card->sinceLastPace = 0; };
  return lim;
}

// chat "100": one day of 300 records and 300 media; chat "200": three days of 7 media; chat "300": a day of
// records only; chat "400": 280 day folders of one media each (a chat kept for most of a year). 601 media.
void seed(Card& card) {
  const std::string big = dayDirPath("100", "2026-12-07");
  card.mkdirs(big);
  char n[32];
  for (int i = 0; i < 300; ++i) {
    std::snprintf(n, sizeof n, "/%d.json", 5000 + i);
    card.files[big + n] = "{}";
    std::snprintf(n, sizeof n, "/%d.jpg", 5000 + i);
    card.files[big + n] = "jpegbytes";
  }
  for (const char* day : {"2026-12-01", "2026-12-02", "2026-12-03"}) {
    const std::string d = dayDirPath("200", day);
    card.mkdirs(d);
    for (int i = 0; i < 7; ++i) {
      std::snprintf(n, sizeof n, "/o%d.ogg", i + 1);
      card.files[d + n] = "ogg";
    }
    card.files[d + "/index.jsonl"] = "{}\n";
  }
  const std::string q = dayDirPath("300", "2026-12-05");
  card.mkdirs(q);
  for (int i = 0; i < 40; ++i) {
    std::snprintf(n, sizeof n, "/%d.json", 100 + i);
    card.files[q + n] = "{}";
  }
  for (int m = 1; m <= 10; ++m)
    for (int d = 1; d <= 28; ++d) {
      char day[16];
      std::snprintf(day, sizeof day, "2025-%02d-%02d", m, d);
      card.mkdirs(dayDirPath("400", day));
      card.files[dayDirPath("400", day) + "/1.png"] = "png";
    }
}
constexpr size_t kSeeded = 601;

std::string key(const MediaRef& m) { return m.chat + "/" + m.day + "/" + m.name; }

// Every page to the end from `cursor`, counting each row.
MediaPage walkOn(SlowCard& card, MediaPageLimits lim, std::string cursor, std::map<std::string, int>& seen) {
  MediaPage pg;
  for (int pages = 0; pages < 500; ++pages) {
    pg = mediaPage(card, "", cursor, lim);
    for (const MediaRef& m : pg.rows) ++seen[key(m)];
    if (pg.end == MediaPage::End::Done) break;
    cursor = pg.cursor;
  }
  return pg;
}

}  // namespace e2z78

static void test_e2z78_an_empty_store_is_one_done_page() {
  e2z78::SlowCard card;
  const MediaPage pg = mediaPage(card, "", "", e2z78::limits(card));
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);
  TEST_ASSERT_EQUAL_size_t(0, pg.rows.size());
  TEST_ASSERT_TRUE(pg.cursor.empty());
}

static void test_e2z78_the_first_row_is_of_the_newest_day_across_chats() {
  using namespace e2z78;
  SlowCard card;
  seed(card);
  for (const char* c : {"900", "050"}) {   // a newer day in two chats whose names sort after and before "100"
    card.mkdirs(dayDirPath(c, "2026-12-09"));
    card.files[dayDirPath(c, "2026-12-09") + "/7.jpg"] = "new";
  }
  card.mkdirs(dayDirPath("100", "undated"));
  card.files[dayDirPath("100", "undated") + "/u.jpg"] = "old";
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  lim.rows = 10000;
  const MediaPage pg = mediaPage(card, "", "", lim);
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);
  TEST_ASSERT_EQUAL_size_t(kSeeded + 3, pg.rows.size());
  TEST_ASSERT_EQUAL_STRING("050/2026-12-09/7.jpg", key(pg.rows[0]).c_str());   // newest day, chats by name inside it
  TEST_ASSERT_EQUAL_STRING("900/2026-12-09/7.jpg", key(pg.rows[1]).c_str());
  TEST_ASSERT_EQUAL_STRING("2026-12-07", pg.rows[2].day.c_str());
  TEST_ASSERT_EQUAL_STRING("undated", pg.rows.back().day.c_str());               // undated last
  for (size_t i = 1; i < pg.rows.size(); ++i)   // never an older day before a newer one
    TEST_ASSERT_TRUE(pg.rows[i].day == "undated" || pg.rows[i - 1].day == "undated" ? pg.rows[i].day == "undated"
                                                                                       : pg.rows[i - 1].day >= pg.rows[i].day);
}

static void test_e2z78_the_whole_store_comes_in_bounded_pages_by_cursor() {
  using namespace e2z78;
  SlowCard card;
  seed(card);
  const MediaPageLimits lim = limits(card);
  std::map<std::string, int> seen;
  std::string cursor;
  size_t pages = 0;
  uint32_t longestPage = 0, longestFolders = 0, longestDayStep = 0;
  for (bool done = false; !done && pages < 500; ++pages) {
    const size_t pacesBefore = card.paces, stepsBefore = card.steps, seenBefore = card.seen.size();
    const uint32_t t0 = g_clk;
    card.sinceLastPace = 0;   // a page's end hands the task back (the request answers)
    const MediaPage pg = mediaPage(card, "", cursor, lim);
    TEST_ASSERT_TRUE(pg.steps == card.steps - stepsBefore);
    TEST_ASSERT_TRUE(pg.steps == 0 || card.paces - pacesBefore == pg.steps - 1);   // a pace between every two steps
    // The folder steps: the root and every chat's folder of days, each read whole, names only, on every page.
    size_t folderSteps = 0;
    uint32_t foldersMs = 0;
    for (size_t k = seenBefore; k < card.seen.size(); ++k) {
      const StepSeen& st = card.seen[k];
      if (!st.sizes) {
        ++folderSteps;
        TEST_ASSERT_TRUE(st.max == SIZE_MAX);   // whole
        TEST_ASSERT_TRUE(k - seenBefore < 5);   // before any day step
        foldersMs += 2 + (uint32_t)st.got;
        longestFolders = std::max(longestFolders, 2 + (uint32_t)st.got);
      } else {
        TEST_ASSERT_TRUE(st.max == lim.stepEntries && st.got <= lim.stepEntries);   // a day step: the entry cap
        longestDayStep = std::max(longestDayStep, 2 + 30 * (uint32_t)st.got);
      }
    }
    TEST_ASSERT_EQUAL_size_t(5, folderSteps);   // the root and the 4 chats, every page
    longestPage = std::max(longestPage, g_clk - t0 - foldersMs);
    TEST_ASSERT_TRUE(pg.rows.size() <= lim.rows);
    for (const MediaRef& m : pg.rows) ++seen[key(m)];
    done = pg.end == MediaPage::End::Done;
    if (!done) {
      TEST_ASSERT_TRUE(pg.end == MediaPage::End::More);
      TEST_ASSERT_TRUE(validMediaCursor(pg.cursor));
      TEST_ASSERT_FALSE(pg.cursor == cursor);   // every page moves the cursor
    }
    cursor = pg.cursor;
  }
  TEST_ASSERT_EQUAL_size_t(kSeeded, seen.size());   // every media file
  for (const auto& kv : seen) TEST_ASSERT_EQUAL_INT_MESSAGE(1, kv.second, kv.first.c_str());   // once
  TEST_ASSERT_TRUE(pages > 6);
  TEST_ASSERT_EQUAL_UINT32(2 + 280, longestFolders);                  // the 280-day chat's folder, read whole
  TEST_ASSERT_TRUE(longestDayStep <= 2 + 30 * 16);
  TEST_ASSERT_TRUE(longestPage <= lim.budgetMs + longestDayStep);     // past the folders: budget plus one step
  TEST_ASSERT_TRUE(card.longestUnpaced <= std::max(longestFolders, longestDayStep));   // one step at most unpaced
}

static void test_e2z78_a_busy_or_failing_card_hands_back_its_cursor() {
  using namespace e2z78;
  SlowCard card;
  seed(card);
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  lim.rows = 10000;
  card.busyAt = 8;   // a day step of the first page
  const MediaPage a = mediaPage(card, "", "", lim);
  TEST_ASSERT_TRUE(a.end == MediaPage::End::Busy);
  TEST_ASSERT_TRUE(validMediaCursor(a.cursor) && !a.cursor.empty());
  card.busyAt = 0;
  card.failAt = card.steps + 1;   // the root: the page ends with an error and its own cursor
  const MediaPage b = mediaPage(card, "", a.cursor, lim);
  TEST_ASSERT_TRUE(b.end == MediaPage::End::Error && b.cursor == a.cursor && b.rows.empty());
  card.failAt = 0;
  const MediaPage c = mediaPage(card, "", b.cursor, lim);
  TEST_ASSERT_TRUE(c.end == MediaPage::End::Done);
  std::set<std::string> seen;
  for (const MediaPage* p : {&a, &b, &c})
    for (const MediaRef& m : p->rows) TEST_ASSERT_TRUE_MESSAGE(seen.insert(key(m)).second, key(m).c_str());
  TEST_ASSERT_EQUAL_size_t(kSeeded, seen.size());
  TEST_ASSERT_FALSE(a.unread || b.unread || c.unread);
}

static void test_e2z78_a_store_that_changes_between_pages_is_walked_on() {
  using namespace e2z78;
  SlowCard card;
  seed(card);
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  std::map<std::string, int> seen;
  MediaPage pg = mediaPage(card, "", "", lim);   // 50 rows into chat 100's big day
  for (const MediaRef& m : pg.rows) ++seen[key(m)];
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::More);
  TEST_ASSERT_EQUAL_STRING("2026-12-07/100/", pg.cursor.substr(0, 15).c_str());
  // Between pages: a file lands at the end of the day being read, a day already read gets a file, a later day goes,
  // and a whole new day folder appears that sorts before the cursor (an earlier page's place: not walked again).
  card.files[dayDirPath("100", "2026-12-07") + "/9999.jpg"] = "new";
  card.removeTree(dayDirPath("200", "2026-12-02"));
  card.files[dayDirPath("300", "2026-12-05") + "/77.png"] = "new";
  card.mkdirs(dayDirPath("500", "2026-12-10"));
  card.files[dayDirPath("500", "2026-12-10") + "/1.jpg"] = "new";
  pg = walkOn(card, lim, pg.cursor, seen);
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);   // it ends
  for (int i = 0; i < 300; ++i)   // every file of the day being read that stayed is listed, once
    TEST_ASSERT_EQUAL_INT(1, seen["100/2026-12-07/" + std::to_string(5000 + i) + ".jpg"]);
  TEST_ASSERT_TRUE(seen.count("100/2026-12-07/9999.jpg"));
  TEST_ASSERT_TRUE(seen.count("300/2026-12-05/77.png"));
  TEST_ASSERT_FALSE(seen.count("500/2026-12-10/1.jpg"));   // before the cursor: the next listing shows it
  for (const auto& kv : seen) TEST_ASSERT_TRUE(kv.first.find("200/2026-12-02/") == std::string::npos);
}

// The stated limit (ruling 171 item 4): an entry removed or renamed before the cursor in the day being read shifts
// the positions by one, so in that walk one row that stayed is skipped (a removal) or one is shown twice (an
// entry that lands before the cursor). Pinned exactly as it is.
static void test_e2z78_an_entry_gone_or_added_before_the_cursor_shifts_one_row() {
  using namespace e2z78;
  for (const bool removal : {true, false}) {
    SlowCard card;
    seed(card);
    const std::string day = dayDirPath("600", "2026-12-11");   // the newest day: read first
    card.mkdirs(day);
    for (const char* f : {"a.jpg", "b.jpg", "c.jpg", "d.jpg"}) card.files[day + "/" + f] = "x";
    MediaPageLimits lim = limits(card);
    lim.budgetMs = 0;
    lim.rows = 1;
    std::map<std::string, int> seen;
    MediaPage pg = mediaPage(card, "", "", lim);   // one row: a.jpg, the cursor after it
    for (const MediaRef& m : pg.rows) ++seen[key(m)];
    TEST_ASSERT_EQUAL_STRING("2026-12-11/600/1", pg.cursor.c_str());
    if (removal) card.files.erase(day + "/a.jpg");   // e.g. a finished download's rename
    else card.files[day + "/0.jpg"] = "new";
    lim.rows = 50;
    walkOn(card, lim, pg.cursor, seen);
    TEST_ASSERT_EQUAL_INT(removal ? 0 : 1, seen["600/2026-12-11/b.jpg"]);   // one that stayed: skipped
    TEST_ASSERT_EQUAL_INT(removal ? 1 : 2, seen["600/2026-12-11/a.jpg"]);   // or shown twice
    TEST_ASSERT_EQUAL_INT(1, seen["600/2026-12-11/c.jpg"]);
    TEST_ASSERT_EQUAL_INT(1, seen["600/2026-12-11/d.jpg"]);
    TEST_ASSERT_EQUAL_size_t(kSeeded + 4, seen.size());   // nothing else moves (0.jpg, before the cursor: next time)
  }
}

// Ruling 172 A: the order list costs no heap block per (day, chat) pair (a string per pair took internal heap on
// every page). Counted: one page over 400 day folders makes about as many allocations as over 40.
namespace e2z78 {
long g_news = 0;
// A card whose folder reads allocate only the answer's own block (names fit the small-string buffer), so the
// count below is the walk's own.
struct LeanCard : nimbus::tgarc::Fs {
  std::map<std::string, std::vector<Entry>> folders;
  bool exists(const std::string&) override { return false; }
  bool mkdirs(const std::string&) override { return false; }
  std::unique_ptr<nimbus::tgarc::Writer> openWrite(const std::string&, bool) override { return nullptr; }
  std::unique_ptr<nimbus::tgarc::Reader> openRead(const std::string&) override { return nullptr; }
  bool rename(const std::string&, const std::string&) override { return false; }
  bool remove(const std::string&) override { return false; }
  bool removeTree(const std::string&) override { return false; }
  int64_t size(const std::string&) override { return -1; }
  std::vector<Entry> list(const std::string& dir) override {
    const auto it = folders.find(dir);
    return it == folders.end() ? std::vector<Entry>() : it->second;
  }
};
long newsFor(int days) {
  LeanCard card;
  for (int i = 0; i < days; ++i) {
    char day[16];
    std::snprintf(day, sizeof day, "2025-%02d-%02d", 1 + i / 28 % 12, 1 + i % 28);
    char chat[16];
    std::snprintf(chat, sizeof chat, "-10012345678%02d", i / 336);   // a group chat id; a second one past 336 days
    auto& root = card.folders[kRoot];
    if (root.empty() || root.back().name != chat) root.push_back({chat, true, 0});
    card.folders[chatDirPath(chat)].push_back({day, true, 0});
    card.folders[dayDirPath(chat, day)].push_back({"1.png", false, 3});
  }
  MediaPageLimits lim;
  lim.rows = 1;
  const long before = g_news;
  const MediaPage pg = mediaPage(card, "", "", lim);
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::More);
  return g_news - before;
}
}  // namespace e2z78

static void test_e2z78_the_order_list_takes_no_heap_block_per_pair() {
  const long few = e2z78::newsFor(40), many = e2z78::newsFor(400);
  char msg[64];
  std::snprintf(msg, sizeof msg, "allocations: 40 days %ld, 400 days %ld", few, many);
  TEST_ASSERT_TRUE_MESSAGE(many - few < 40, msg);   // vectors' growth only (a block per pair: 360 more)
}

// Ruling 172 B: an unreadable chat folder or day is passed and said; only the root ends the page with an error.
struct FailingCard : e2z78::SlowCard {
  std::set<std::string> bad, partial;   // partial: one entry read, then the error
  Step listSome(const std::string& dir, size_t skip, size_t max, uint32_t stepMs, bool sizes,
                std::vector<Entry>& out) override {
    if (bad.count(dir)) return Step::Error;
    const Step st = SlowCard::listSome(dir, skip, max, stepMs, sizes, out);
    if (!partial.count(dir)) return st;
    if (out.size() > 1) out.resize(1);
    return Step::Error;
  }
};

static void test_e2z78_an_unreadable_folder_is_passed_and_said() {
  using namespace e2z78;
  FailingCard card;
  seed(card);
  card.bad = {dayDirPath("100", "2026-12-07")};
  card.partial = {chatDirPath("200")};   // fails after its first day: that day is walked (ruling 173 item 2)
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  std::map<std::string, int> seen;
  bool unread = false;
  std::string cursor;
  MediaPage pg;
  for (int pages = 0; pages < 100; ++pages) {
    pg = mediaPage(card, "", cursor, lim);
    unread |= pg.unread;
    TEST_ASSERT_TRUE(pg.end != MediaPage::End::Error);
    for (const MediaRef& m : pg.rows) ++seen[key(m)];
    if (pg.end == MediaPage::End::Done) break;
    cursor = pg.cursor;
  }
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);   // the walk ends
  TEST_ASSERT_TRUE(unread);                           // and says what it passed
  TEST_ASSERT_EQUAL_size_t(280 + 7, seen.size());     // chat 400's days and 200's first day (100's day unread)
  TEST_ASSERT_EQUAL_INT(1, seen["200/2026-12-01/o1.ogg"]);
  TEST_ASSERT_FALSE(seen.count("200/2026-12-02/o1.ogg"));
  card.bad = {kRoot};                                 // only the root ends a page with an error
  const MediaPage r = mediaPage(card, "", "2026-12-03/200/0", lim);
  TEST_ASSERT_TRUE(r.end == MediaPage::End::Error && r.cursor == "2026-12-03/200/0");
}

// Ruling 172 C: the all-chats walk leaves out the "restored" folder the route does not show.
static void test_e2z78_the_restored_folder_never_fills_a_page() {
  using namespace e2z78;
  SlowCard card;
  const std::string r = dayDirPath(kRestoredChat, "2026-12-12");
  card.mkdirs(r);
  for (int i = 0; i < 80; ++i) card.files[r + "/r" + std::to_string(1000 + i) + ".jpg"] = "x";
  card.mkdirs(dayDirPath("5", "2026-12-01"));
  card.files[dayDirPath("5", "2026-12-01") + "/1.jpg"] = "x";
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  const MediaPage pg = mediaPage(card, "", "", lim);
  TEST_ASSERT_EQUAL_size_t(1, pg.rows.size());
  TEST_ASSERT_EQUAL_STRING("5", pg.rows[0].chat.c_str());
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);
}

// Ruling 172 D: "more" only when a row is there: a page that fills on the last media ends done.
static void test_e2z78_a_page_that_fills_on_the_last_row_is_done() {
  using namespace e2z78;
  for (const size_t cap : {size_t(50), size_t(200)}) {
    SlowCard card;
    const std::string d = dayDirPath("7", "2026-12-01");
    card.mkdirs(d);
    for (size_t i = 0; i < cap; ++i) card.files[d + "/" + std::to_string(10000 + i) + ".jpg"] = "x";
    MediaPageLimits lim = limits(card);
    lim.budgetMs = 0;
    lim.rows = cap;
    MediaPage pg = mediaPage(card, cap == 50 ? "" : "7", "", lim);
    TEST_ASSERT_EQUAL_size_t(cap, pg.rows.size());
    TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);
    card.files[d + "/99999.jpg"] = "x";   // one more: now "more" is true, and the next page holds it
    pg = mediaPage(card, cap == 50 ? "" : "7", "", lim);
    TEST_ASSERT_TRUE(pg.end == MediaPage::End::More);
    const MediaPage next = mediaPage(card, cap == 50 ? "" : "7", pg.cursor, lim);
    TEST_ASSERT_EQUAL_size_t(1, next.rows.size());
    TEST_ASSERT_TRUE(next.end == MediaPage::End::Done);
  }
}

static void test_e2z78_one_chat_and_the_cursor_forms() {
  using namespace e2z78;
  SlowCard card;
  seed(card);
  MediaPageLimits lim = limits(card);
  lim.budgetMs = 0;
  lim.rows = 10;
  std::vector<MediaRef> rows;
  MediaPage pg;
  std::string cursor;
  do {   // the one-chat folder view pages with the same cursor
    pg = mediaPage(card, "200", cursor, lim);
    rows.insert(rows.end(), pg.rows.begin(), pg.rows.end());
    cursor = pg.cursor;
  } while (pg.end == MediaPage::End::More);
  TEST_ASSERT_TRUE(pg.end == MediaPage::End::Done);
  TEST_ASSERT_EQUAL_size_t(21, rows.size());
  for (const MediaRef& m : rows) TEST_ASSERT_EQUAL_STRING("200", m.chat.c_str());
  TEST_ASSERT_EQUAL_STRING("2026-12-03", rows[0].day.c_str());   // newest day first
  TEST_ASSERT_TRUE(validMediaCursor(""));
  TEST_ASSERT_TRUE(validMediaCursor("2026-12-03/200/7"));
  TEST_ASSERT_TRUE(validMediaCursor("undated/restored/0"));
  TEST_ASSERT_TRUE(validMediaCursor("2026-12-03/-1001234/0"));
  TEST_ASSERT_FALSE(validMediaCursor("200"));
  TEST_ASSERT_FALSE(validMediaCursor("200/2026-12-03/7"));   // the chat-first form is gone
  TEST_ASSERT_FALSE(validMediaCursor("../x"));
  TEST_ASSERT_FALSE(validMediaCursor("2026-12-03/200/x"));
  TEST_ASSERT_FALSE(validMediaCursor("bad/200/1"));
  TEST_ASSERT_FALSE(validMediaCursor("2026-12-03/200"));
  TEST_ASSERT_FALSE(validMediaCursor("2026-12-03/200/99999999999"));
  TEST_ASSERT_TRUE(mediaPage(card, "", "200/2026-12-03/7", lim).end == MediaPage::End::Error);
}

// ---- outbound send sites: every path to Telegram passes an archive hook ----------

namespace src {

std::string readFile(const char* path) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return std::string();
  std::string s;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  std::fclose(f);
  return s;
}

// Code only: comments blanked (string and char literals kept), so a word in a
// comment never counts as a call.
std::string stripComments(const std::string& in) {
  std::string out = in;
  for (size_t i = 0; i < out.size(); ++i) {
    if (out[i] == '"' || out[i] == '\'') {
      const char q = out[i];
      for (++i; i < out.size() && out[i] != q; ++i)
        if (out[i] == '\\') ++i;
    } else if (out.compare(i, 2, "//") == 0) {
      while (i < out.size() && out[i] != '\n') out[i++] = ' ';
    } else if (out.compare(i, 2, "/*") == 0) {
      const size_t e = out.find("*/", i + 2);
      const size_t stop = e == std::string::npos ? out.size() : e + 2;
      for (; i < stop; ++i)
        if (out[i] != '\n') out[i] = ' ';
      --i;
    }
  }
  return out;
}

// [begin, end) of the body of the function whose definition starts with `sig`.
std::pair<size_t, size_t> bodyOf(const std::string& code, const std::string& sig) {
  const size_t at = code.find(sig);
  if (at == std::string::npos) return {0, 0};
  size_t i = code.find('{', at);
  int depth = 0;
  for (size_t j = i; j < code.size(); ++j) {
    const char c = code[j];
    if (c == '"' || c == '\'') {
      for (++j; j < code.size() && code[j] != c; ++j)
        if (code[j] == '\\') ++j;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}' && --depth == 0) {
      return {i, j + 1};
    }
  }
  return {0, 0};
}

std::vector<size_t> findAll(const std::string& code, const std::string& needle) {
  std::vector<size_t> at;
  for (size_t p = code.find(needle); p != std::string::npos; p = code.find(needle, p + 1)) at.push_back(p);
  return at;
}

bool inside(size_t pos, std::pair<size_t, size_t> b) { return pos >= b.first && pos < b.second; }

int countIn(const std::string& code, const std::string& needle, std::pair<size_t, size_t> b) {
  int n = 0;
  for (size_t p : findAll(code, needle)) n += inside(p, b) ? 1 : 0;
  return n;
}

}  // namespace src

// Lane E2-SML3 N16 on the device: the archive asks the list in force, and a tick with nobody on it owes nothing (a tick that
// owes runs again at once). Nor does one in the pause after a try that Telegram gave nothing for (E2-SML5).
static void test_the_device_waits_while_nobody_is_allowed() {
  const std::string code = src::stripComments(src::readFile("src/agent/tg_archive.cpp"));
  TEST_ASSERT_TRUE(code.find("g_arc->setNobodyAllowed(telegram::nobodyAllowed);") != std::string::npos);
  TEST_ASSERT_TRUE(code.find("return token.length() && g_arc->pending() && !g_arc->nobodyAllowed();") != std::string::npos);
  TEST_ASSERT_TRUE(code.find("if (kOneJobATick && g_arc->resting(millis())) return false;") != std::string::npos);
  TEST_ASSERT_TRUE(code.find("if (!mayDownload(token)) return false;") != std::string::npos);
}

// Lane E2-ASK2: a card with buttons goes out whole and without formatting (doSendAsIs), from the reply queue alone. It is archived
// as it is queued, like every text of send().
static void cardIsArchived(const std::string& code) {
  const auto card = src::bodyOf(code, "bool sendAsIs(const String& chatId, const String& text, const nimbus::net::TgButtons& buttons) {");
  const auto queued = src::bodyOf(code, "static nimbus::net::TgTry sendQueued(const PendingReply& r) {");
  TEST_ASSERT_TRUE(card.second > card.first && queued.second > queued.first);
  TEST_ASSERT_EQUAL_INT(2, (int)src::findAll(code, "doSendAsIs(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "doSendAsIs(", queued));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "doSendMessage(", queued));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundText(", card));
  TEST_ASSERT_TRUE(code.find("tgarchive::onOutboundText(", card.first) < code.find("queueReplyParts(", card.first));
  // Whole or not at all, every character of it: no cleaning as for a model's text, and nothing cut behind the last part.
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "splitDeliverable(", card));
  TEST_ASSERT_EQUAL_INT(0, src::countIn(code, "telegramParts(", card));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "kTelegramMaxParts", card));
}

static void test_every_outbound_send_site_passes_an_archive_hook() {
  const std::string code = src::stripComments(src::readFile("src/agent/telegram.cpp"));
  TEST_ASSERT_TRUE_MESSAGE(code.size() > 10000, "telegram.cpp not found (run from the repo root)");
  // The request is written in one place, by either engine's one raw send (lane E2-LAT4).
  const auto wire = src::bodyOf(code, "static bool writeMessage(");
  const auto raw = src::bodyOf(code, "static bool doSendMessageRaw(");
  const std::string rest = code.substr(raw.second);
  const auto earlier = src::bodyOf(rest, "static bool doSendMessageRaw(");
  // Lane E2-ASK2: and by editText, other words for a message that is there already (the card he just answered). No send.
  TEST_ASSERT_EQUAL_size_t(4, src::findAll(code, "writeMessage(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "writeMessage(", src::bodyOf(code, "bool editText(")));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "writeMessage(", raw));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(rest, "writeMessage(", earlier));
  // The send seam is doSendMessageImpl (one part of the deliver function, with the
  // reply_to id); doSendMessage stays a thin delivery-only wrapper over it.
  const auto deliver = src::bodyOf(code, "static bool doSendMessageImpl(");
  const auto wrap = src::bodyOf(code, "static nimbus::net::TgTry doSendMessage(const char* chatId, const char* text) {");
  const auto direct = src::bodyOf(code, "static bool sendNow(const char* chatId, const char* text, int64_t replyTo = 0, nimbus::net::TgSend* proved = nullptr) {");
  const auto media = src::bodyOf(code, "static nimbus::net::TgSend sendMediaItem(const Item& m, bool tell = true) {");
  // The media upload is factored out of the media item's send: the method table, the one upload,
  // and the synchronous send the voice reply uses (it archives what Telegram accepted).
  const auto methodTable = src::bodyOf(code, "static MediaMethod mediaMethod(const char* kind) {");
  const auto upload = src::bodyOf(code, "static nimbus::net::TgReceipt uploadMedia(");
  const auto now = src::bodyOf(code, "MediaReceipt sendMediaNow(");
  const auto send = src::bodyOf(code, "bool send(const String& chatId, const String& text, bool block) {");
  const auto poll = src::bodyOf(code, "void pollTask(void*) {");
  // Lane RB-TS1: the reply queue's one drain (the poll loop and a turn's reply both call it).
  const auto drain = src::bodyOf(code, "static void drainReplyQueue(bool haveToken) {");
  const auto page = src::bodyOf(code, "static void fetchOnePage(");
  // Lane E2-DEV: engine 2's one-part send (telegram::sendPart), hooked like sendNow.
  const auto part = src::bodyOf(code, "bool sendPartImpl(const String& chatId, const std::string& part, bool mayWait) {");
  // Lane E2-RPT2: a part of a sub-agent's results, tried again while Telegram is away: archived once it is out.
  const auto result = src::bodyOf(code, "bool sendResultImpl(const String& chatId, const std::string& part, bool& left, uint8_t& unsure) {");
  const auto tried = src::bodyOf(code, "static nimbus::net::TgPartEnd triedPart(");   // both of them send here
  const auto asIs = src::bodyOf(code, "static nimbus::net::TgTry doSendAsIs(const PendingReply& r) {");   // cardIsArchived
  for (auto b : {wire, raw, deliver, wrap, direct, media, send, poll, drain, page, methodTable, upload, now, part, result, tried, asIs})
    TEST_ASSERT_TRUE(b.second > b.first);

  // 1. Every Telegram send method on the wire sits in one of the two wire functions.
  const char* methods[] = {"sendMessage", "sendDocument", "sendPhoto", "sendVoice", "sendAudio",
                           "sendVideo", "sendAnimation", "sendSticker", "sendMediaGroup", "sendVideoNote"};
  int wireSites = 0;
  for (const char* m : methods)
    for (size_t p : src::findAll(code, m)) {
      ++wireSites;
      TEST_ASSERT_TRUE_MESSAGE(src::inside(p, wire) || src::inside(p, methodTable), m);
    }
  TEST_ASSERT_EQUAL_INT(5, wireSites);   // sendMessage + the four media methods

  // 2. The wire primitives are called only from their hooked owners.
  for (size_t p : src::findAll(code, "doSendMessageRaw(")) {
    if (code.compare(p - 12, 12, "static bool ") == 0) continue;   // either engine's definition
    TEST_ASSERT_TRUE_MESSAGE(src::inside(p, deliver) || src::inside(p, asIs), "doSendMessageRaw called outside its two owners");
  }
  for (size_t p : src::findAll(code, "httpmp::post("))
    TEST_ASSERT_TRUE_MESSAGE(src::inside(p, upload), "httpmp::post called outside uploadMedia");
  // uploadMedia: its definition and its two hooked callers, nothing else.
  TEST_ASSERT_EQUAL_INT(3, (int)src::findAll(code, "uploadMedia(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "uploadMedia(", media));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "uploadMedia(", now));
  TEST_ASSERT_EQUAL_INT(1, (int)src::findAll(code, "mediaMethod(").size() - 1);   // + its definition
  // doSendMessage (delivery only): the definition and the reply-queue drain (drainReplyQueue); the
  // wrapper forwards to doSendMessageImpl, and the hooked sendNow calls it directly.
  // Nothing else calls either. The drain sends a part, or a card of the newer engine, over sendQueued.
  TEST_ASSERT_EQUAL_INT(2, (int)src::findAll(code, "doSendMessage(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "sendQueued(", drain));
  cardIsArchived(code);
  TEST_ASSERT_EQUAL_INT(4, (int)src::findAll(code, "doSendMessageImpl(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "doSendMessageImpl(", wrap));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "doSendMessageImpl(", direct));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "doSendMessageImpl(", tried));
  TEST_ASSERT_EQUAL_INT(3, (int)src::findAll(code, "triedPart(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "triedPart(", part));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "triedPart(", result));

  // 3. One archive hook per outbound entry point, and no other.
  const int hooks = (int)src::findAll(code, "tgarchive::onOutbound").size();
  TEST_ASSERT_EQUAL_INT(7, hooks);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundText(", part));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "if (ok) agent::tgarchive::onOutboundText(", result));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundText(", send));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundText(", direct));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundMedia(", media));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onOutboundMedia(", now));
  // The hook comes before the send in each; the synchronous send archives only a
  // message Telegram accepted (after the upload, under its receipt).
  TEST_ASSERT_TRUE(code.find("tgarchive::onOutboundMedia(", media.first) < code.find("uploadMedia(", media.first));
  TEST_ASSERT_TRUE(code.find("uploadMedia(", now.first) < code.find("if (r.ok)", now.first));
  TEST_ASSERT_TRUE(code.find("if (r.ok)", now.first) < code.find("tgarchive::onOutboundMedia(", now.first));
  TEST_ASSERT_TRUE(code.find("tgarchive::onOutboundText(", direct.first) < code.find("doSendMessageImpl(", direct.first));
  TEST_ASSERT_TRUE(code.find("tgarchive::onOutboundText(", part.first) < code.find("triedPart(", part.first));

  // 4. Inbound: one hook, where the page is read, before the turn path parses it.
  TEST_ASSERT_EQUAL_INT(2, (int)src::findAll(code, "tgarchive::onInboundPage(").size());
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onInboundPage(", page));
  // The other: the TGINJECT pages (test builds only), plain and settle-marked, both
  // through archiveInjected and the same receive path.
  const auto arc = src::bodyOf(code, "static void archiveInjected(const char* body, size_t len) {");
  TEST_ASSERT_TRUE(arc.second > arc.first);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "tgarchive::onInboundPage(", arc));
  const auto inj = src::bodyOf(code, "static void drainInjectedPage() {");
  TEST_ASSERT_TRUE(inj.second > inj.first);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "archiveInjected(", inj));
  const auto settled = src::bodyOf(code, "static void drainSettledInject() {");
  TEST_ASSERT_TRUE(settled.second > settled.first);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "archiveInjected(", settled));
  TEST_ASSERT_TRUE(code.find("tgarchive::onInboundPage(", page.first) < code.find("parsePageBody(", page.first));

  // 5. No other source file talks to the Telegram send API.
  const char* others[] = {"src/main.cpp", "src/agent/orchestrator_e1.cpp", "src/agent/orchestrator_common.cpp",
                          "src/agent/files_subsystem.cpp",
                          "src/agent/memory_subsystem.cpp", "src/agent/adapters/http_multipart.cpp",
                          "src/agent/provider_verify.cpp", "src/net/webui.cpp", "src/test_console.cpp"};
  for (const char* f : others) {
    const std::string oc = src::stripComments(src::readFile(f));
    TEST_ASSERT_TRUE_MESSAGE(!oc.empty(), f);
    for (const char* m : methods) TEST_ASSERT_TRUE_MESSAGE(oc.find(m) == std::string::npos, f);
  }
}

// Storm leg a, run 3 (24 Oct): the SPONTANEOUS owner notices - the once-per-boot
// settings-full notice (sendOwnerNotice) and the storm breakers' notices
// (sendGuardNotice) - were pumped only with a bot token and never captured as the
// owner chat's history row, so a device with no armed Telegram channel told its
// owner nothing (told_once 0 on the no-bot unit). The reply-borne class was fixed
// at the engine seam (finding 2); this pins the device seam the spontaneous class
// crosses: the pumps run with or without a token, and a notice the queue took is
// captured as the chat's assistant row - the unarmed owner's one channel - with
// the log line worded so the storm's notice counting never double-counts a row
// plus a "sent"/"queued" log line for the same notice.
static void test_spontaneous_owner_notices_reach_the_unarmed_channel() {
  const std::string code = src::stripComments(src::readFile("src/agent/telegram.cpp"));
  TEST_ASSERT_TRUE_MESSAGE(code.size() > 10000, "telegram.cpp not found (run from the repo root)");

  // 1. Both senders route through routeNotice, which captures the delivered notice as
  //    the chat's assistant row (the owner chat's, or with no Telegram owner the web
  //    chat's), and only after the queue took it (the capture follows the send check).
  const auto owner = src::bodyOf(code, "static void sendOwnerNotice(");
  const auto guard = src::bodyOf(code, "static void sendGuardNotice(");
  const auto route = src::bodyOf(code, "static Routed routeNotice(");
  TEST_ASSERT_TRUE(owner.second > owner.first);
  TEST_ASSERT_TRUE(guard.second > guard.first);
  TEST_ASSERT_TRUE(route.second > route.first);
  for (auto b : {owner, guard}) TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "routeNotice(", b));
  // E2-NTC1: the capture is notice::recordRow: engine 1's same assistant row, engine 2's recorded notice (tagged e2).
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "notice::recordRow(", route));
  const size_t sendCheck = code.find("!send(", route.first);
  TEST_ASSERT_TRUE(sendCheck < route.second);
  TEST_ASSERT_TRUE(sendCheck < code.find("notice::recordRow(", route.first));

  // 2. The pumps run on every poll cycle, token or not: no haveToken gate may
  //    return before them (leg a graded 0 notices on the no-bot unit because of it).
  TEST_ASSERT_EQUAL_INT(0, (int)src::findAll(code, "haveToken) sendStorageNotice").size());
  TEST_ASSERT_EQUAL_INT(0, (int)src::findAll(code, "haveToken) sendFileStoreNotice").size());
  const auto poll = src::bodyOf(code, "void pollTask(void*) {");
  TEST_ASSERT_TRUE(poll.second > poll.first);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "sendStorageNotice();", poll));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "sendFileStoreNotice();", poll));

  // 3. The log line names the delivery honestly: the armed line ("sent"/"queued for
  //    the owner", what the storm's log grading counts) only under enabled(); the
  //    unarmed line says "captured for the owner", which never double-counts with
  //    the row the senders now write.
  for (auto b : {owner, guard}) {
    TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "enabled()", b));
    TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "captured for the owner", b));
    TEST_ASSERT_TRUE(code.find("captured for the owner", b.first) > code.find("enabled()", b.first));
  }
}

namespace src {

// Offsets of `code` that lie inside an #ifdef NIMBUS_TEST block (not its #else).
std::vector<std::pair<size_t, size_t>> testOnlyRanges(const std::string& code) {
  std::vector<std::pair<size_t, size_t>> out;
  std::vector<int> stack;   // 1 = NIMBUS_TEST branch, 0 = anything else
  size_t start = 0;
  for (size_t at = 0; at < code.size();) {
    const size_t eol = code.find('\n', at) == std::string::npos ? code.size() : code.find('\n', at);
    std::string line = code.substr(at, eol - at);
    line.erase(0, line.find_first_not_of(" \t"));
    const bool wasTest = std::find(stack.begin(), stack.end(), 1) != stack.end();
    if (line.rfind("#ifdef NIMBUS_TEST", 0) == 0 || line.rfind("#if defined(NIMBUS_TEST)", 0) == 0)
      stack.push_back(1);
    else if (line.rfind("#if", 0) == 0) stack.push_back(0);
    else if (line.rfind("#else", 0) == 0 && !stack.empty()) stack.back() = stack.back() == 1 ? 0 : 0;
    else if (line.rfind("#endif", 0) == 0 && !stack.empty()) stack.pop_back();
    const bool isTest = std::find(stack.begin(), stack.end(), 1) != stack.end();
    if (!wasTest && isTest) start = eol;
    if (wasTest && !isTest) out.emplace_back(start, at);
    at = eol + 1;
  }
  return out;
}

}  // namespace src

// TGINJECT media is test-build only: every mention of its pieces in the firmware
// sources sits inside #ifdef NIMBUS_TEST (or #if defined(NIMBUS_TEST)).
static void test_tginject_media_is_test_build_only() {
  const char* files[] = {"src/agent/telegram.cpp", "src/agent/telegram.h", "src/agent/tg_archive.cpp",
                         "src/agent/tg_archive.h"};
  const char* names[] = {"injectRawPage", "drainInjectedPage", "copyLocalInject", "InjectedFile",
                         "localInjectPath", "s_injBody", "local_"};
  int seen = 0;
  for (const char* f : files) {
    const std::string code = src::stripComments(src::readFile(f));
    TEST_ASSERT_TRUE_MESSAGE(!code.empty(), f);
    const auto ranges = src::testOnlyRanges(code);
    for (const char* n : names)
      for (size_t p : src::findAll(code, n)) {
        ++seen;
        bool guarded = false;
        for (const auto& r : ranges) guarded |= p >= r.first && p < r.second;
        TEST_ASSERT_TRUE_MESSAGE(guarded, (std::string(f) + ": " + n).c_str());
      }
  }
  TEST_ASSERT_TRUE(seen >= 10);
}

// The factory sweep removes the whole durable store root on the card, and the
// archive root is inside it; the final mop removes it again. Retention stays out:
// the device pass and its battery-day sweep never name the archive or remove a
// tree, and the retention exemption names the same root as the archive.
static void test_factory_sweep_covers_the_archive_root() {
  const std::string code = src::stripComments(src::readFile("src/agent/memory_subsystem.cpp"));
  const auto erase = src::bodyOf(code, "bool eraseDurableStore() {");
  const auto mop = src::bodyOf(code, "bool finalSweepPass() {");
  TEST_ASSERT_TRUE(erase.second > erase.first && mop.second > mop.first);
  TEST_ASSERT_TRUE(src::countIn(code, "g_haveSd ? \"/mem\" : \"/data\"", erase) == 1);
  TEST_ASSERT_TRUE(src::countIn(code, "rmTree(*g_fs, root)", erase) == 1);
  TEST_ASSERT_TRUE(src::countIn(code, "rmTreeIfPresent(*g_fs, root)", mop) == 1);
  TEST_ASSERT_EQUAL_INT(0, std::string(kRoot).compare(0, 5, "/mem/"));
  // Anchored on the name and first parameter only (the pass now returns a status).
  for (const char* sig : {"pruneRetention(int retentionDays", "pruneBatteryDays(uint32_t cutoffDay"}) {
    const auto body = src::bodyOf(code, sig);
    TEST_ASSERT_TRUE_MESSAGE(body.second > body.first, sig);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, src::countIn(code, "/mem/tg", body), sig);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, src::countIn(code, "rmTree", body), sig);
  }
  TEST_ASSERT_EQUAL_STRING(kRoot, nimbus::orch::kTgArchiveRoot);
  TEST_ASSERT_TRUE(nimbus::orch::isRetentionExempt(kRoot));
}

// Lane E2-Z3 (G37): with a card, Erase Storage wipes /mem on the card; engine 2 keeps the owner's notes
// (pinned rules, facts, the unpinned shelf) on internal flash at /data/notes, so the erase wipes that
// folder too, on engine 2 only, and a failure there fails the erase.
static void test_erase_storage_wipes_engine_2s_notes() {
  const std::string code = src::stripComments(src::readFile("src/agent/memory_subsystem.cpp"));
  const auto erase = src::bodyOf(code, "bool eraseDurableStore() {");
  TEST_ASSERT_TRUE(erase.second > erase.first);
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "ok = (!LittleFS.exists(kNotesRoot) || rmTree(LittleFS, kNotesRoot)) && ok;", erase));
  TEST_ASSERT_EQUAL_INT(1, src::countIn(code, "if (g_haveSd)", erase));
  TEST_ASSERT_TRUE(code.find("constexpr char kNotesRoot[] = \"/data/notes\";") != std::string::npos);
}

// Lane E2-Z11 (review of wave 1): every writer under /data/notes takes the memory lock the erase holds and
// refuses once an erase runs, so nothing is written between the wipe and the restart.
static void test_the_notes_writers_wait_for_and_refuse_an_erase() {
  const std::string notes = src::stripComments(src::readFile("src/agent/notes_device.cpp"));
  // E2-Z15 item 12: the flash branch serves the owner and, on a no-card boot, a member (onFlash): the same writer.
  const size_t owner = notes.find("if (onFlash(person)) {\n      memory::Lock g;\n      if (memory::erasing()) return false;");
  TEST_ASSERT_TRUE_MESSAGE(owner != std::string::npos, "the owner branch of DeviceNotesIo::write");
  TEST_ASSERT_TRUE(notes.find("writeFileAtomic(p.c_str(), bytes, \"notes\")", owner) != std::string::npos);
  const std::string mig = src::stripComments(src::readFile("src/agent/migrate_device.cpp"));
  const size_t marker = mig.find("saved = writeFileAtomic(kRulesMarkerPath, next, \"rules_import\");");
  TEST_ASSERT_TRUE(marker != std::string::npos);
  const size_t guard = mig.rfind("if (memory::erasing())", marker);
  const size_t lock = mig.rfind("memory::Lock", marker);
  TEST_ASSERT_TRUE_MESSAGE(guard != std::string::npos && marker - guard < 400 && lock != std::string::npos &&
                               marker - lock < 400,
                           "the rules-import marker write");
}

// ---- replays cost no index scan ----------------------------------------------

// A re-served update (an album held over several polls, a page re-served after a busy
// slot or a restart) used to read the day's whole index from the card each time, under
// the card lock on the poll task. The ring of updates seen this boot skips the card
// entirely, and a fresh boot's check stops at the first matching line.
static void test_replay_against_a_large_index_costs_no_scan() {
  Card card;
  Archive a(card);
  std::vector<std::string> ups;
  for (int i = 1; i <= 1000; ++i) ups.push_back(update(i, "9", kOct18, text("row")));
  for (size_t at = 0; at < ups.size(); at += 50) {
    std::vector<std::string> chunk(ups.begin() + (long)at, ups.begin() + (long)std::min(at + 50, ups.size()));
    const std::string p = page(chunk);
    a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  }
  const size_t indexBytes = card.files[idx("9", "2026-10-18")].size();
  TEST_ASSERT_TRUE(indexBytes > 50000);
  // The last page, replayed three times in the same boot: no read, no lookup at all.
  const std::string last = page({ups[997], ups[998], ups[999]});
  const int opens = card.readOpens, exists = card.existsCalls;
  const size_t served = card.bytesServed;
  for (int r = 0; r < 3; ++r) TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(last.data(), last.size(), {kOct18, 0}));
  TEST_ASSERT_EQUAL_INT(opens, card.readOpens);
  TEST_ASSERT_EQUAL_INT(exists, card.existsCalls);
  TEST_ASSERT_EQUAL_size_t(served, card.bytesServed);
  // A fresh boot: the first replay checks the card once per update and stops reading
  // the index at the first hit (an early row costs a small part of the file) ...
  Archive b(card);
  const std::string early = page({ups[2]});
  const size_t before = card.bytesServed;
  TEST_ASSERT_EQUAL_INT(0, b.captureInboundPage(early.data(), early.size(), {kOct18, 0}));
  TEST_ASSERT_TRUE(card.bytesServed - before < indexBytes / 50);
  // ... and the next replays of it read nothing.
  const size_t after = card.bytesServed;
  const int opens2 = card.readOpens;
  for (int r = 0; r < 3; ++r) b.captureInboundPage(early.data(), early.size(), {kOct18, 0});
  TEST_ASSERT_EQUAL_size_t(after, card.bytesServed);
  TEST_ASSERT_EQUAL_INT(opens2, card.readOpens);
  TEST_ASSERT_EQUAL_UINT32(4, b.stats().dupes);
  TEST_ASSERT_EQUAL_INT(0, card.violations);
}

// The ring is a fixed size: an update that fell out of it is checked on the card again
// (still deduped, never written twice).
static void test_seen_ring_overflow_still_dedupes() {
  Card card;
  Archive a(card);
  std::vector<std::string> ups;
  for (int i = 1; i <= 200; ++i) ups.push_back(update(i, "9", kOct18, text("x")));
  for (const std::string& u : ups) {
    const std::string p = page({u});
    a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  }
  const auto files = card.files;
  for (const std::string& u : ups) {
    const std::string p = page({u});
    TEST_ASSERT_EQUAL_INT(0, a.captureInboundPage(p.data(), p.size(), {kOct18, 0}));
  }
  TEST_ASSERT_TRUE(files == card.files);
  TEST_ASSERT_EQUAL_UINT32(200, a.stats().dupes);
}

// ---- one download per Telegram file (22 Oct) ------------------------------------

// The turn path fetched the photo into its staging file: the archive, waiting for the
// same file, copies it in. The job ends "ok" and Telegram is never asked again.
static void test_adopt_shares_the_turn_paths_download() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["P"] = fakes::bytes(170000, 9);
  const std::string p = page({update(31, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":1280,\"height\":960}]")});
  a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  TEST_ASSERT_EQUAL_UINT32(1, a.pending());
  Card lfs;
  lfs.mkdirs("/audio");
  lfs.files["/audio/tgattach.bin"] = src.files["P"];
  TEST_ASSERT_TRUE(a.adoptMedia("9", 31, kOct18, "P", lfs.openRead("/audio/tgattach.bin").get()) == Adopted::Whole);
  TEST_ASSERT_EQUAL_UINT32(0, a.pending());
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/31.jpg"] == src.files["P"]);
  TEST_ASSERT_FALSE(card.files.count("/mem/tg/9/2026-10-18/31.jpg.part"));
  JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("ok", ev["st"] | "");
  drain(a, src);
  TEST_ASSERT_EQUAL_INT(0, src.opens);   // one download in all
  TEST_ASSERT_EQUAL_UINT32(1, a.stats().mediaOk);
  // And the reverse: the archive's finished file is what the turn path copies.
  TEST_ASSERT_EQUAL_STRING("/mem/tg/9/2026-10-18/31.jpg", a.mediaFor("9", 31, kOct18, "P").c_str());
  TEST_ASSERT_EQUAL_STRING("", a.mediaFor("9", 31, kOct18, "other").c_str());
  TEST_ASSERT_EQUAL_STRING("", a.mediaFor("9", 32, kOct18, "P").c_str());
}

// Another rendition (the turn path reads the 800 px photo, the archive keeps the
// largest): the turn's download is kept at once as the item's turn copy with its own
// status line, so the item is on the card at turn time, and the full-size job stays
// queued as an upgrade. A failed copy leaves the job queued; a voice note shares the
// one file as before.
static void test_adopt_keeps_the_turn_copy_of_another_rendition() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["big"] = fakes::bytes(900000, 3);
  const std::string p = page({update(41, "9", kOct18,
      "\"photo\":[{\"file_id\":\"mid\",\"width\":1280,\"height\":960,\"file_size\":200000},"
      "{\"file_id\":\"big\",\"width\":2560,\"height\":1920,\"file_size\":900000}]")});
  a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  Card lfs;
  lfs.mkdirs("/audio");
  lfs.files["/audio/tgattach.bin"] = fakes::bytes(200000, 4);
  TEST_ASSERT_TRUE(a.adoptMedia("9", 41, kOct18, "mid", lfs.openRead("/audio/tgattach.bin").get()) == Adopted::TurnCopy);
  const std::string dir = "/mem/tg/9/2026-10-18/";
  TEST_ASSERT_TRUE(card.files[dir + "41.turn.jpg"] == lfs.files["/audio/tgattach.bin"]);
  TEST_ASSERT_FALSE(card.files.count(dir + "41.turn.jpg.part"));
  TEST_ASSERT_FALSE(card.files.count(dir + "41.jpg"));
  TEST_ASSERT_EQUAL_UINT32(1, a.pending());   // the full size is still due
  TEST_ASSERT_EQUAL_UINT32(1, a.stats().turnCopies);
  TEST_ASSERT_EQUAL_UINT32(0, a.stats().mediaOk);
  JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("media", ev["ev"] | "");
  TEST_ASSERT_EQUAL_STRING("41", ev["ref"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", ev["st"] | "");
  TEST_ASSERT_EQUAL_STRING("turn", ev["copy"] | "");
  TEST_ASSERT_EQUAL_STRING("41.turn.jpg", ev["file"] | "");
  // At turn time the item reads ok, from the turn's copy, with the full size due.
  {
    RowPage pg = readItemRows(card, "9", "2026-10-18", 0, 10);
    TEST_ASSERT_EQUAL_size_t(1, pg.rows.size());
    JsonDocument r = parseLine(pg.rows[0]);
    TEST_ASSERT_EQUAL_STRING("ok", r["st"] | "");
    TEST_ASSERT_EQUAL_STRING("turn", r["copy"] | "");
    TEST_ASSERT_EQUAL_STRING("41.turn.jpg", r["file"] | "");
    TEST_ASSERT_EQUAL_STRING("pending", r["full"] | "");
  }
  // The turn's copy is never handed back as the full-size file.
  TEST_ASSERT_EQUAL_STRING("", a.mediaFor("9", 41, kOct18, "mid").c_str());
  // A replayed turn keeps the copy it has: no second copy, no second line.
  const size_t linesBefore = card.lines(idx("9", "2026-10-18")).size();
  TEST_ASSERT_TRUE(a.adoptMedia("9", 41, kOct18, "mid", lfs.openRead("/audio/tgattach.bin").get()) == Adopted::TurnCopy);
  TEST_ASSERT_EQUAL_size_t(linesBefore, card.lines(idx("9", "2026-10-18")).size());
  // The upgrade: the archive's own full-size download follows, with its own line.
  drain(a, src);
  TEST_ASSERT_EQUAL_INT(1, src.opens);
  TEST_ASSERT_TRUE(card.files[dir + "41.jpg"] == src.files["big"]);
  TEST_ASSERT_FALSE(card.files.count(dir + "41.turn.jpg"));   // the full size replaces the turn's copy
  JsonDocument up = parseLine(card.lines(idx("9", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("ok", up["st"] | "");
  TEST_ASSERT_EQUAL_STRING("41.jpg", up["file"] | "");
  TEST_ASSERT_TRUE(up["copy"].isNull());
  {
    RowPage pg = readItemRows(card, "9", "2026-10-18", 0, 10);
    JsonDocument r = parseLine(pg.rows[0]);
    TEST_ASSERT_EQUAL_STRING("ok", r["st"] | "");
    TEST_ASSERT_EQUAL_STRING("41.jpg", r["file"] | "");
    TEST_ASSERT_TRUE(r["copy"].isNull());
  }
  // A restart before the upgrade: the turn's line is not final, the full size is
  // fetched again.
  {
    const std::string q = page({update(43, "9", kOct18,
        "\"photo\":[{\"file_id\":\"mid2\",\"width\":1280,\"height\":960},"
        "{\"file_id\":\"big2\",\"width\":2560,\"height\":1920}]")});
    a.captureInboundPage(q.data(), q.size(), {kOct18, 0});
    TEST_ASSERT_TRUE(a.adoptMedia("9", 43, kOct18, "mid2", lfs.openRead("/audio/tgattach.bin").get()) == Adopted::TurnCopy);
    Archive b(card);
    TEST_ASSERT_EQUAL_INT(1, b.resumePending());
  }
  // A missing staging file: the job stays queued for the archive's own fetch.
  const std::string v = page({update(42, "9", kOct18, "\"voice\":{\"file_id\":\"V\",\"duration\":2}")});
  a.captureInboundPage(v.data(), v.size(), {kOct18, 0});
  const uint32_t before = a.pending();
  TEST_ASSERT_TRUE(a.adoptMedia("9", 42, kOct18, "V", lfs.openRead("/audio/none.ogg").get()) == Adopted::No);
  TEST_ASSERT_EQUAL_UINT32(before, a.pending());
  lfs.files["/audio/tgvoice.ogg"] = fakes::bytes(9000, 5);
  // The same file: one copy, the job is done.
  TEST_ASSERT_TRUE(a.adoptMedia("9", 42, kOct18, "V", lfs.openRead("/audio/tgvoice.ogg").get()) == Adopted::Whole);
  TEST_ASSERT_EQUAL_UINT32(before - 1, a.pending());
  TEST_ASSERT_TRUE(card.files[dir + "42.ogg"] == lfs.files["/audio/tgvoice.ogg"]);
  TEST_ASSERT_FALSE(card.files.count(dir + "42.turn.ogg"));
  TEST_ASSERT_EQUAL_INT(0, card.violations);
}

// Lane E2-LAT3, the new engine: the turn keeps the item in the chat's own store and the archive is told where. Nothing is
// written then (the reply waits for nothing); the next step copies the very file from there and Telegram is not asked.
static void test_a_held_copy_is_archived_after_the_turn() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["P"] = fakes::bytes(82000, 9);
  const std::string p = page({update(31, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":800,\"height\":600}]")});
  a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  card.mkdirs("/mem/blobs");
  card.files["/mem/blobs/ab.jpg"] = src.files["P"];
  const auto before = card.files;
  a.holdCopy(31, "P", "/mem/blobs/ab.jpg", 82000);
  a.holdCopy(32, "P", "/mem/blobs/ab.jpg", 82000);   // no such item: nothing
  TEST_ASSERT_TRUE_MESSAGE(before == card.files, "written before the reply");
  drain(a, src);
  TEST_ASSERT_EQUAL_INT(0, src.opens);
  TEST_ASSERT_EQUAL_UINT32(0, a.pending());
  TEST_ASSERT_EQUAL_UINT32(1, a.stats().mediaOk);
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/31.jpg"] == src.files["P"]);
  TEST_ASSERT_TRUE(card.files["/mem/blobs/ab.jpg"] == src.files["P"]);   // the chat's own stays
  TEST_ASSERT_EQUAL_STRING("ok", parseLine(card.lines(idx("9", "2026-10-18")).back())["st"] | "");
  TEST_ASSERT_EQUAL_INT(0, card.violations);
}

// The held copy is gone, or the card refuses the write: Telegram has it. A restart before the copy: the same.
static void test_without_the_held_copy_telegram_is_asked() {
  for (const char* how : {"gone", "refused", "restart"}) {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["P"] = fakes::bytes(82000, 9);
    const std::string p = page({update(31, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":800,\"height\":600}]")});
    a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
    card.mkdirs("/mem/blobs");
    if (how[0] != 'g') card.files["/mem/blobs/ab.jpg"] = src.files["P"];
    a.holdCopy(31, "P", "/mem/blobs/ab.jpg", 82000);
    if (std::string(how) == "refused") card.failRenameOnce = true;
    Archive b(card);
    if (std::string(how) == "restart") TEST_ASSERT_EQUAL_INT(1, b.resumePending());
    Archive& left = b.pending() ? b : a;
    drain(left, src);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, src.opens, how);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, left.pending(), how);
    TEST_ASSERT_TRUE_MESSAGE(card.files["/mem/tg/9/2026-10-18/31.jpg"] == src.files["P"], how);
    TEST_ASSERT_FALSE_MESSAGE(card.files.count("/mem/tg/9/2026-10-18/31.jpg.part"), how);
  }
}

// Review T1, T3: a card's read that breaks off gives a short count and then the end of the file, never an error. The copy is
// then no copy: Telegram is asked for the whole item, and nothing short is ever called saved. The smaller size kept in its
// stead when the full one fails is held to the same length.
struct CutCard : Card {
  size_t endAt = 40960;
  std::unique_ptr<nimbus::tgarc::Reader> openRead(const std::string& p) override {
    auto r = Card::openRead(p);
    if (r && p.compare(0, 11, "/mem/blobs/") == 0) static_cast<R*>(r.get())->data.resize(endAt);
    return r;
  }
};
static void test_a_held_copy_cut_short_is_no_copy() {
  for (size_t endAt : {size_t(0), size_t(1), size_t(40960), size_t(81999)}) {
    CutCard card;
    card.endAt = endAt;
    Archive a(card);
    TgSource src;
    src.files["P"] = fakes::bytes(82000, 9);
    const std::string p = page({update(31, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":800,\"height\":600}]")});
    a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
    card.mkdirs("/mem/blobs");
    card.files["/mem/blobs/ab.jpg"] = src.files["P"];
    a.holdCopy(31, "P", "/mem/blobs/ab.jpg", 82000);
    drain(a, src);
    TEST_ASSERT_EQUAL_INT(1, src.opens);
    TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/31.jpg"] == src.files["P"]);
    for (const std::string& l : card.lines(idx("9", "2026-10-18"))) {
      JsonDocument d = parseLine(l);
      if (d["ev"].is<const char*>() && std::string(d["st"] | "") == "ok") TEST_ASSERT_EQUAL_INT(82000, d["bytes"] | 0);
    }
  }
  CutCard card;   // the full size cannot be had and the smaller one breaks off: nothing is kept in its stead
  Archive a(card);
  TgSource src;
  src.failOpens = 99;
  const std::string p = page({update(41, "9", kOct18,
      "\"photo\":[{\"file_id\":\"mid\",\"width\":800,\"height\":600},{\"file_id\":\"big\",\"width\":1280,\"height\":960}]")});
  a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  card.mkdirs("/mem/blobs");
  card.files["/mem/blobs/cd.jpg"] = fakes::bytes(82000, 4);
  a.holdCopy(41, "mid", "/mem/blobs/cd.jpg", 82000);
  drain(a, src);
  TEST_ASSERT_EQUAL_UINT32(0, a.stats().turnCopies);
  TEST_ASSERT_EQUAL_size_t(0, card.files.count("/mem/tg/9/2026-10-18/41.turn.jpg"));
}

// Review T4: a long held copy gives way to a waiting turn between two slices, keeps no part, and starts anew when nobody
// waits; the 3 s of a tick do not end it (it could never be whole then).
static void test_a_held_copy_gives_way_and_is_made_later() {
  Card card;
  Archive a(card);
  TgSource src;
  src.files["V"] = fakes::bytes(1000000, 9);
  const std::string p = page({update(42, "9", kOct18, "\"voice\":{\"file_id\":\"V\",\"duration\":200}")});
  a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
  card.mkdirs("/mem/blobs");
  card.files["/mem/blobs/ef.ogg"] = src.files["V"];
  a.holdCopy(42, "V", "/mem/blobs/ef.ogg", 1000000);
  uint8_t buf[8192];
  uint32_t ms = 0;
  int slices = 0;
  const std::function<uint32_t()> now = [&] { return ms += 500; };   // every slice half a second
  const std::function<bool()> after3 = [&] { return ++slices == 3; };
  TEST_ASSERT_EQUAL((int)Step::Partial, (int)a.downloadStep(src, buf, sizeof buf, 3000, now, after3));
  TEST_ASSERT_EQUAL_INT(3, slices);
  TEST_ASSERT_EQUAL_size_t(0, card.files.count("/mem/tg/9/2026-10-18/42.ogg.part"));
  TEST_ASSERT_EQUAL_UINT32(1, a.pending());
  const std::function<bool()> never = [] { return false; };
  TEST_ASSERT_EQUAL((int)Step::Done, (int)a.downloadStep(src, buf, sizeof buf, 3000, now, never));
  TEST_ASSERT_TRUE(card.files["/mem/tg/9/2026-10-18/42.ogg"] == src.files["V"]);
  TEST_ASSERT_EQUAL_INT(0, src.opens);
}

// The turn read a smaller size than the archive keeps: the full size is fetched, and the turn's is written beside it only
// when that fails, until it comes.
static void test_a_held_smaller_size_is_kept_only_when_the_full_one_fails() {
  for (int fails : {0, 1, 99}) {
    Card card;
    Archive a(card);
    TgSource src;
    src.files["big"] = fakes::bytes(170000, 3);
    src.failOpens = fails;
    const std::string p = page({update(41, "9", kOct18,
        "\"photo\":[{\"file_id\":\"mid\",\"width\":800,\"height\":600},{\"file_id\":\"big\",\"width\":1280,\"height\":960}]")});
    a.captureInboundPage(p.data(), p.size(), {kOct18, 0});
    card.mkdirs("/mem/blobs");
    card.files["/mem/blobs/cd.jpg"] = fakes::bytes(82000, 4);
    a.holdCopy(41, "mid", "/mem/blobs/cd.jpg", 82000);
    drain(a, src);
    const std::string dir = "/mem/tg/9/2026-10-18/";
    TEST_ASSERT_EQUAL_UINT32(fails ? 1 : 0, a.stats().turnCopies);
    TEST_ASSERT_EQUAL(fails < 99, card.files.count(dir + "41.jpg") == 1);
    TEST_ASSERT_EQUAL(fails == 99, card.files.count(dir + "41.turn.jpg") == 1);
    if (fails < 99) TEST_ASSERT_TRUE(card.files[dir + "41.jpg"] == src.files["big"]);
    TEST_ASSERT_EQUAL_UINT32(0, a.pending());
    TEST_ASSERT_EQUAL_INT(0, card.violations);
  }
}

// A job whose file is already on the card (it landed, and a restart lost its status
// line) ends with an "ok" line, so its row never stays "pending" over a file that is
// there; nothing is downloaded.
static void test_a_file_already_on_the_card_ends_its_job_with_a_status_line() {
  Card card;
  Archive a(card);
  TgSource src;
  captureOneMedia(a, 70, "D", 100);
  card.files["/mem/tg/9/2026-10-18/70.bin"] = fakes::bytes(100, 1);
  TEST_ASSERT_TRUE(step(a, src) == Step::Done);
  TEST_ASSERT_EQUAL_INT(0, src.opens);
  TEST_ASSERT_EQUAL_UINT32(0, a.pending());
  JsonDocument ev = parseLine(card.lines(idx("9", "2026-10-18")).back());
  TEST_ASSERT_EQUAL_STRING("media", ev["ev"] | "");
  TEST_ASSERT_EQUAL_STRING("70", ev["ref"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", ev["st"] | "");
  TEST_ASSERT_EQUAL_UINT64(100, ev["bytes"] | 0ull);
  TEST_ASSERT_EQUAL_UINT32(1, a.stats().mediaOk);
}

// The status fold over every combination of what the index says and what the card
// holds (the class, not one case): "ok" exactly when a copy is on the card, the turn's
// copy named only when it is the best one, "pending" exactly when the file is still
// to be fetched, a final failure shown as written, and never an empty status.
static void checkFold(const MediaFacts& f) {
  const ItemStatus s = foldMediaStatus(f);
  char msg[200];
  std::snprintf(msg, sizeof msg, "row=%s ev=%s inc=%d full=%d turn=%d window=%d -> %s/%s", f.rowSt.c_str(),
                f.lastEv.c_str(), f.incompleteEvs, (int)f.fullOnCard, (int)f.turnOnCard, (int)f.inResumeWindow,
                s.st.c_str(), s.full.c_str());
  const bool onCard = f.fullOnCard || f.turnOnCard;
  TEST_ASSERT_FALSE_MESSAGE(s.st.empty(), msg);
  TEST_ASSERT_EQUAL_MESSAGE(onCard, s.st == "ok", msg);
  TEST_ASSERT_EQUAL_MESSAGE(f.turnOnCard && !f.fullOnCard, s.turnCopy, msg);
  TEST_ASSERT_EQUAL_MESSAGE(s.turnCopy, !s.full.empty(), msg);
  const std::string due = s.turnCopy ? s.full : s.st;   // the full-size file's state
  const std::string& e = f.lastEv;
  const bool waiting = (e.empty() && f.rowSt == "pending") || (e == "incomplete" && f.incompleteEvs < (int)kMaxTries);
  const bool stillFetched = !f.fullOnCard && f.inResumeWindow && waiting;
  TEST_ASSERT_EQUAL_MESSAGE(stillFetched, due == "pending", msg);
  if (!onCard && (e == "failed" || e.rfind("not archived", 0) == 0)) TEST_ASSERT_EQUAL_STRING_MESSAGE(e.c_str(), s.st.c_str(), msg);
  if (!onCard && e == "incomplete" && !stillFetched) TEST_ASSERT_EQUAL_STRING_MESSAGE("incomplete", s.st.c_str(), msg);
}

static void test_media_status_fold_property() {
  const char* rowSts[] = {"pending", "ok", "not archived: too large"};
  const char* evs[] = {"", "ok", "failed", "incomplete", "not archived: too large"};
  int cases = 0;
  for (const char* row : rowSts)
    for (const char* ev : evs)
      for (int inc = 0; inc <= (int)kMaxTries; ++inc)
        for (int bits = 0; bits < 8; ++bits) {
          MediaFacts f;
          f.rowSt = row;
          f.lastEv = ev;
          f.incompleteEvs = inc;
          f.fullOnCard = bits & 1;
          f.turnOnCard = bits & 2;
          f.inResumeWindow = bits & 4;
          checkFold(f);
          ++cases;
        }
  TEST_ASSERT_EQUAL_INT(3 * 5 * (kMaxTries + 1) * 8, cases);
}

// A day's page as the web view gets it: item rows only (each status line folded into
// its item), every media row's status as the card shows it, paged by items.
static void test_day_items_fold_their_status_lines() {
  Card card;
  TgSource src;
  const int64_t oldDate = kOct18 - 15 * 86400;   // 2026-10-03: past the resume window
  {
    Archive a(card);
    for (int d = 15; d >= 1; --d) {
      const std::string t = page({update(100 + d, "9", kOct18 - 86400LL * d, text("day"))});
      a.captureInboundPage(t.data(), t.size(), {0, 0});
    }
    captureOneMedia(a, 60, "OLD", 100);   // queued before a restart (Telegram no longer has it)
  }
  {
    // The old item: a pending row with no outcome, on a day the resume pass no longer reads.
    Archive a(card);
    const std::string q = page({update(61, "9", oldDate, "\"voice\":{\"file_id\":\"OLD\"}")});
    a.captureInboundPage(q.data(), q.size(), {0, 0});
  }   // restart: nothing queued in RAM
  Archive a(card);
  src.files["P"] = fakes::bytes(3000, 1);
  src.files["V"] = fakes::bytes(2000, 2);
  src.gone.insert("G");
  const std::string p = page({update(51, "9", kOct18, "\"photo\":[{\"file_id\":\"P\",\"width\":800,\"height\":600}]"),
                              update(52, "9", kOct18, "\"voice\":{\"file_id\":\"V\"}"),
                              update(53, "9", kOct18, "\"document\":{\"file_id\":\"G\",\"file_name\":\"g.pdf\"}"),
                              update(54, "9", kOct18, text("hello"))});
  a.captureInboundPage(p.data(), p.size(), {0, 0});
  a.resumePending();   // the item 60 from before the restart is fetched too (not in src: failed)
  drain(a, src);
  captureOneMedia(a, 55, "LATE", 10);   // queued, not fetched yet
  captureOneMedia(a, 56, "W", 10);
  card.files["/mem/tg/9/2026-10-18/56.bin"] = fakes::bytes(10, 3);   // landed, its line lost
  RowPage pg = readItemRows(card, "9", "2026-10-18", 0, 100);
  std::map<long long, std::string> st;
  for (const std::string& raw : pg.rows) {
    JsonDocument r = parseLine(raw);
    TEST_ASSERT_TRUE_MESSAGE(r["ev"].isNull(), raw.c_str());   // no status line is a row
    st[r["u"] | 0ll] = r["st"] | "";
  }
  TEST_ASSERT_EQUAL_size_t(7, pg.rows.size());
  TEST_ASSERT_FALSE(pg.more);
  TEST_ASSERT_EQUAL_STRING("failed", st[60].c_str());
  TEST_ASSERT_EQUAL_STRING("ok", st[51].c_str());
  TEST_ASSERT_EQUAL_STRING("ok", st[52].c_str());
  TEST_ASSERT_EQUAL_STRING("failed", st[53].c_str());
  TEST_ASSERT_EQUAL_STRING("ok", st[54].c_str());   // text: complete in its record
  TEST_ASSERT_EQUAL_STRING("pending", st[55].c_str());
  TEST_ASSERT_EQUAL_STRING("ok", st[56].c_str());
  // Paged by items: the status lines never count against a page.
  RowPage p1 = readItemRows(card, "9", "2026-10-18", 0, 3);
  TEST_ASSERT_EQUAL_size_t(3, p1.rows.size());
  TEST_ASSERT_TRUE(p1.more);
  TEST_ASSERT_EQUAL_size_t(3, p1.next);
  RowPage p2 = readItemRows(card, "9", "2026-10-18", p1.next, 100);
  TEST_ASSERT_EQUAL_size_t(4, p2.rows.size());
  TEST_ASSERT_FALSE(p2.more);
  // Past the resume window, a file that never came is "missing", not "pending".
  RowPage old = readItemRows(card, "9", "2026-10-03", 0, 10);
  TEST_ASSERT_EQUAL_size_t(2, old.rows.size());   // that day's text, and the voice note
  JsonDocument o = parseLine(old.rows[1]);
  TEST_ASSERT_EQUAL_INT64(61, o["u"] | 0ll);
  TEST_ASSERT_EQUAL_STRING("missing", o["st"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", parseLine(old.rows[0])["st"] | "");
  // An unreadable line is skipped, never passed through into the page.
  card.files[idx("9", "2026-10-18")] += "{not json\n";
  TEST_ASSERT_EQUAL_size_t(7, readItemRows(card, "9", "2026-10-18", 0, 100).rows.size());
  TEST_ASSERT_FALSE(readItemRows(card, "../x", "2026-10-18", 0, 3).more);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_archive_path_predicate);
  RUN_TEST(test_names_and_days);
  RUN_TEST(test_local_inject_path);
  RUN_TEST(test_split_result_spans);
  RUN_TEST(test_meta_largest_photo_and_album_fields);
  RUN_TEST(test_media_ext_never_shadows_a_record);
  RUN_TEST(test_every_parser_kind_has_an_archive_decision);
  RUN_TEST(test_every_content_type_is_archived_or_explicitly_not);
  RUN_TEST(test_inbound_writes_raw_update_and_index_row);
  RUN_TEST(test_replay_of_the_same_page_adds_nothing);
  RUN_TEST(test_replay_restores_an_index_line_lost_to_a_crash);
  RUN_TEST(test_repair_uses_this_updates_trust);
  RUN_TEST(test_secrets_never_reach_the_card);
  RUN_TEST(test_control_bytes_keep_the_index_valid);
  RUN_TEST(test_album_items_share_a_group_and_keep_their_own_names);
  RUN_TEST(test_strangers_are_text_only_and_capped);
  RUN_TEST(test_a_removed_chats_media_is_not_fetched_any_more);
  RUN_TEST(test_a_removed_chats_file_of_any_kind_is_not_fetched);
  RUN_TEST(test_an_empty_list_leaves_the_waiting_files_waiting);
  RUN_TEST(test_the_device_waits_while_nobody_is_allowed);
  RUN_TEST(test_stranger_rotation_holds_the_global_budget);
  RUN_TEST(test_stranger_table_never_evicts);
  RUN_TEST(test_stranger_budget_survives_a_restart);
  RUN_TEST(test_stranger_overflow_replay_is_not_charged_twice);
  RUN_TEST(test_naming_property_no_collisions);
  RUN_TEST(test_streamed_download_any_size_up_to_the_limit);
  RUN_TEST(test_over_the_limit_is_not_archived);
  RUN_TEST(test_write_failure_mid_way_leaves_part_and_incomplete_row);
  RUN_TEST(test_budget_stops_and_resumes_where_it_left_off);
  RUN_TEST(test_a_transfer_paused_at_the_very_end_completes);
  RUN_TEST(test_a_server_that_ignores_resume_gets_a_whole_fetch);
  RUN_TEST(test_source_errors_retry_then_fail_with_a_row);
  RUN_TEST(test_sml5_the_pause_grows_while_telegram_is_unreachable);
  RUN_TEST(test_resume_pass_after_a_reboot);
  RUN_TEST(test_queue_overflow_is_never_a_loss);
  RUN_TEST(test_outbound_text_is_archived_whole_before_splitting);
  RUN_TEST(test_outbound_day_without_a_clock_uses_server_time);
  RUN_TEST(test_outbound_media_is_copied);
  RUN_TEST(test_pressure_plan_property);
  RUN_TEST(test_pressure_pass_keeps_newest_and_tells_the_owner_once);
  RUN_TEST(test_retention_pass_deletes_nothing_under_the_archive);
  RUN_TEST(test_fresh_card_without_an_archive_root);
  RUN_TEST(test_absent_card_never_crashes);
  RUN_TEST(test_reading_helpers);
  RUN_TEST(test_e2z78_an_empty_store_is_one_done_page);
  RUN_TEST(test_e2z78_the_first_row_is_of_the_newest_day_across_chats);
  RUN_TEST(test_e2z78_the_whole_store_comes_in_bounded_pages_by_cursor);
  RUN_TEST(test_e2z78_a_busy_or_failing_card_hands_back_its_cursor);
  RUN_TEST(test_e2z78_a_store_that_changes_between_pages_is_walked_on);
  RUN_TEST(test_e2z78_an_entry_gone_or_added_before_the_cursor_shifts_one_row);
  RUN_TEST(test_e2z78_the_order_list_takes_no_heap_block_per_pair);
  RUN_TEST(test_e2z78_an_unreadable_folder_is_passed_and_said);
  RUN_TEST(test_e2z78_the_restored_folder_never_fills_a_page);
  RUN_TEST(test_e2z78_a_page_that_fills_on_the_last_row_is_done);
  RUN_TEST(test_e2z78_one_chat_and_the_cursor_forms);
  RUN_TEST(test_every_outbound_send_site_passes_an_archive_hook);
  RUN_TEST(test_spontaneous_owner_notices_reach_the_unarmed_channel);
  RUN_TEST(test_factory_sweep_covers_the_archive_root);
  RUN_TEST(test_erase_storage_wipes_engine_2s_notes);
  RUN_TEST(test_the_notes_writers_wait_for_and_refuse_an_erase);
  RUN_TEST(test_tginject_media_is_test_build_only);
  RUN_TEST(test_replay_against_a_large_index_costs_no_scan);
  RUN_TEST(test_seen_ring_overflow_still_dedupes);
  RUN_TEST(test_adopt_shares_the_turn_paths_download);
  RUN_TEST(test_adopt_keeps_the_turn_copy_of_another_rendition);
  RUN_TEST(test_a_held_copy_is_archived_after_the_turn);
  RUN_TEST(test_without_the_held_copy_telegram_is_asked);
  RUN_TEST(test_a_held_smaller_size_is_kept_only_when_the_full_one_fails);
  RUN_TEST(test_a_held_copy_cut_short_is_no_copy);
  RUN_TEST(test_a_held_copy_gives_way_and_is_made_later);
  RUN_TEST(test_incomplete_is_retried_within_its_tries);
  RUN_TEST(test_a_file_already_on_the_card_ends_its_job_with_a_status_line);
  RUN_TEST(test_media_status_fold_property);
  RUN_TEST(test_day_items_fold_their_status_lines);
  return UNITY_END();
}
