// test_plain_files_tools - engine 2's files_admin and media tools over engine 1's handlers (lane E2-P-OUT2,
// src/agent/tools_plain_files.cpp). A scripted Claude head on the real wire (txb::Battery) calls each tool
// through `more`; the engine-1 handlers are fakes that record the engine-1 arguments they were given and
// answer as engine 1 does. One test per tool:
//   - the call reaches engine 1's handler with engine 1's arguments (path split into project and name);
//   - the handler's answer reaches the head, engine 1's own tool names renamed to engine 2's;
//   - no tool is in the always-on array: each is listed only behind more, in its group;
//   - a write to a path the file tools may not write (inbox/) never reaches the handler.
#include <unity.h>

#include <ArduinoJson.h>

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "../support/tx_battery/driver.h"
#include "../../src/agent/tools_plain_send.h"   // E2-P-OUT1: send, the one way a stored file reaches the person
#include "nimbus/orch/tool_groups.h"

// The registration is portable; its device part is compiled only with ARDUINO.
#include "../../src/agent/tools_plain_files.cpp"

namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace orch = nimbus::orch;
namespace pf = agent::plainfiles;
namespace it = agent::plain::image_tool;

void setUp() {}
void tearDown() {}

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }
size_t count(const std::string& s, const std::string& part) {
  size_t n = 0;
  for (size_t at = s.find(part); at != std::string::npos; at = s.find(part, at + 1)) n++;
  return n;
}

// One fake engine-1 handler per tool: the engine-1 arguments of each call, and the answer it gives.
struct Fakes {
  std::map<std::string, std::string> got;   // engine-1 name -> the arguments of its last call (JSON)
  std::map<std::string, std::string> answer;
  std::map<std::string, orch::ToolResult> fails;   // engine-1 name -> the failure it answers
  int calls = 0;
  std::map<std::string, bool> store = {{"web/tone.mp3", true}, {"notes/list.txt", false}};   // path -> playable
  std::map<std::string, int> music = {{"song.wav", 1}};
  // Pictures (lane E2-ABL1): the ability's state, the last call, and what the paid call gives.
  orch::AbilityState pictures = orch::AbilityState::Ok;
  it::Ask asked;
  it::Made made = madeAt("images/a-cat.jpg", 1234);
  static it::Made madeAt(const char* path, size_t bytes) {
    it::Made m;
    m.ok = true;
    m.path = path;
    m.bytes = bytes;
    m.as = "1024x1024, gpt-image-2";
    return m;
  }
  orch::ToolHandler h(const char* old) {
    return [this, old](ArduinoJson::JsonObjectConst a, const orch::Principal&) {
      std::string json;
      serializeJson(a, json);
      got[old] = json;
      calls++;
      if (fails.count(old)) return fails[old];
      return orch::ToolResult::ok(answer.count(old) ? answer[old] : std::string("ok ") + old);
    };
  }
  pf::OldHandlers all() {
    pf::OldHandlers o;
    o.stat = h("files.stat");
    o.share = h("files.share");
    o.fetch = h("files.fetch");
    o.pdf = h("files.pdf");
    o.picture.state = [this] { return pictures; };
    o.picture.make = [this](const it::Ask& a, const orch::Principal&) {
      asked = a;
      calls++;
      return made;
    };
    o.play = h("media.play");
    o.pause = h("media.pause");
    o.stop = h("media.stop");
    o.list = h("media.list");
    // E2-OWN1 (B2a): the store and the music folder as the device answers them.
    o.storedAudio = [this](const std::string& project, const std::string& name, const orch::Principal&) {
      pf::StoredAudio a;
      const std::string p = project + "/" + name;
      if (store.count(p)) {
        a.kind = store[p] ? pf::StoredAudio::Playable : pf::StoredAudio::NotAudio;
        a.abs = "/mem/files/" + p;
      }
      return a;
    };
    o.inMusic = [this](const std::string& n) { return music.count(n) > 0; };
    o.audioFiles = [this](const orch::Principal&) {
      std::vector<std::string> v;
      for (const auto& f : store)
        if (f.second) v.push_back(f.first);
      return v;
    };
    return o;
  }
};

struct Rig {
  txb::Battery b;
  Fakes fakes;
  Rig() {
    b.registryDispatch = true;
    orch::registerMore(b.reg);
    pf::registerTools(b.reg, fakes.all());
  }
  // One owner turn: the head calls `name` through more with `args`, then answers.
  void callThroughMore(const std::string& name, const std::string& args) {
    b.model.push(sp::call("more", "{\"name\":\"" + name + "\",\"args\":" + args + "}"));
    b.model.push(sp::say("Done."));
    plain::TurnOutcome out;
    TEST_ASSERT_TRUE(b.owner("please", out).ok());
    TEST_ASSERT_EQUAL(2, (int)b.model.requests().size());
  }
  const std::string& firstBody() { return b.model.requests()[0].body; }
  const std::string& resultBody() { return b.model.requests()[1].body; }
};

// Not in the always-on array (the first request's tools), and listed in its group behind more.
void behindMore(const char* name, const char* group) {
  TEST_ASSERT_EQUAL_STRING(group, orch::toolClassFor(name).group);
  Rig r;
  r.b.model.push(sp::call("more", std::string("{\"group\":\"") + group + "\"}"));
  r.b.model.push(sp::say("Listed."));
  plain::TurnOutcome out;
  TEST_ASSERT_TRUE(r.b.owner("what can you do", out).ok());
  TEST_ASSERT_FALSE_MESSAGE(has(r.firstBody(), std::string("\"name\":\"") + name + "\""), name);
  // The listing (the group result) names it once more than the request before it (the tools index).
  TEST_ASSERT_TRUE_MESSAGE(count(r.resultBody(), name) > count(r.firstBody(), name), r.resultBody().c_str());
}

}  // namespace

void test_image_generate_reaches_image_generate_and_returns_the_stored_path() {
  behindMore("image_generate", "media");
  Rig r;
  r.fakes.made = Fakes::madeAt("art/cat.jpg", 1234);
  r.callThroughMore("image_generate", R"({"prompt":"a cat","path":"art/cat.png","quality":"low"})");
  TEST_ASSERT_EQUAL_STRING("a cat", r.fakes.asked.prompt.c_str());
  TEST_ASSERT_EQUAL_STRING("low", r.fakes.asked.quality.c_str());
  TEST_ASSERT_EQUAL_STRING("art", r.fakes.asked.project.c_str());
  TEST_ASSERT_EQUAL_STRING("cat.png", r.fakes.asked.name.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(r.resultBody(), "saved art/cat.jpg (1234 bytes, 1024x1024, gpt-image-2)"), r.resultBody().c_str());
  // No path: the store names the file from the prompt.
  Rig n;
  n.callThroughMore("image_generate", R"({"prompt":"a dog"})");
  TEST_ASSERT_EQUAL_STRING("a dog", n.fakes.asked.prompt.c_str());
  TEST_ASSERT_EQUAL_STRING("", n.fakes.asked.project.c_str());
}

// The device's half of it (files_subsystem.cpp storeNewImage, pinned in its source): nothing is paid for that could not be
// kept (room for the largest one is asked for under the name it will have, and what refuses is said), the paid call runs outside the store's lock, the name is one that no earlier picture had (own_name.h), and the
// file's ending follows the bytes.
void test_a_picture_is_paid_for_only_when_it_can_be_kept() {
  std::FILE* f = std::fopen("src/agent/files_subsystem.cpp", "rb");
  TEST_ASSERT_NOT_NULL(f);
  std::string src;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) src.append(buf, n);
  std::fclose(f);
  size_t at = src.find("image_tool::Made storeNewImage(");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string body = src.substr(at, src.find("\n}\n", at) - at);
  at = 0;
  for (const char* step : {"turnInFlight()", "available()", "orch::ownName(it::fileStem(", "esp_random()", "{\n    memory::Lock",
                           "checkRoomLocked(project, it::fileName(stem, 0, \"image/png\"), agent::imagegen::kPictureMax, err)", "return no(refusalForHead(err));\n  }\n",
                           "imagegen::make(ask)", "sniffImageMime(", "memory::Lock", "it::fileName(", "g_store.find(", "saveBytes("}) {
    const size_t next = body.find(step, at);
    TEST_ASSERT_TRUE_MESSAGE(next != std::string::npos, step);
    at = next;
  }
}

// Item 41 (board, 22 Dec: 3 of 3). The image tool's words said "(needs an OpenAI key)" to every reader, and a guest whose
// image failed was told that the owner's key was the cause. Whose turn it is decides: no word of a key, a credit or an
// AI service in what `more` lists for anybody but the owner, whatever the tool. Since lane E2-ABL1 the owner reads none for
// a picture either: a Cumulo key makes one too, and the tool is there only while some key can.
void test_no_listing_says_that_a_tool_needs_a_key() {
  Rig r;
  const auto listed = [&](const char* group, orch::Role role) {
    ArduinoJson::JsonDocument args;
    args["group"] = group;
    return orch::moreCall(r.b.reg, args.as<ArduinoJson::JsonObjectConst>(), orch::principalForRole("4848", role)).output;
  };
  TEST_ASSERT_TRUE(has(listed("media", orch::Role::Admin), "image_generate"));
  TEST_ASSERT_FALSE(has(listed("media", orch::Role::Admin), "OpenAI"));
  TEST_ASSERT_TRUE(has(listed("media", orch::Role::Guest), "image_generate"));
  int groups = 0;
  for (const char* g : {"media", "files_admin", "device", "memory", "agents", "people", "models", "docs", "skills", "schedule"}) {
    const std::string l = listed(g, orch::Role::Guest);
    groups += has(l, ": ") && !has(l, "nothing callable");
    for (const char* word : {"OpenAI", "Anthropic", "Mistral", " key ", " key.", "credit"})
      TEST_ASSERT_FALSE_MESSAGE(has(l, word), (std::string(g) + ": " + l).c_str());
  }
  TEST_ASSERT_TRUE(groups >= 2);
}

void test_pdf_write_reaches_files_pdf_and_never_writes_a_read_only_path() {
  behindMore("pdf_write", "files_admin");
  Rig r;
  r.fakes.answer["files.pdf"] = "[file saved: reports/q3.pdf] (2 pages)";
  r.callThroughMore("pdf_write", R"({"path":"reports/q3.pdf","title":"Q3","text":"# Sales"})");
  TEST_ASSERT_EQUAL_STRING(R"({"title":"Q3","text":"# Sales","project":"reports","name":"q3.pdf"})",
                           r.fakes.got["files.pdf"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "[file saved: reports/q3.pdf] (2 pages)"));
  // A path the file tools may not write never reaches the writer.
  Rig ro;
  ro.callThroughMore("pdf_write", R"({"path":"inbox/x.pdf","text":"t"})");
  TEST_ASSERT_EQUAL(0, ro.fakes.calls);
  TEST_ASSERT_TRUE_MESSAGE(has(ro.resultBody(), "inbox/x.pdf is read-only here"), ro.resultBody().c_str());
}

void test_share_file_reaches_files_share() {
  behindMore("share_file", "files_admin");
  Rig r;
  r.fakes.answer["files.share"] = "docs/plan.md is no longer shared";
  r.callThroughMore("share_file", R"({"path":"docs/plan.md","share":false})");
  TEST_ASSERT_EQUAL_STRING(R"({"project":"docs","name":"plan.md","share":false})", r.fakes.got["files.share"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "docs/plan.md is no longer shared"));
}

void test_file_stat_reaches_files_stat() {
  behindMore("file_stat", "files_admin");
  Rig r;
  r.fakes.answer["files.stat"] = "docs/plan.md: 812 bytes, kind=doc, createdAt=1763000000";
  r.callThroughMore("file_stat", R"({"path":"docs/plan.md"})");
  TEST_ASSERT_EQUAL_STRING(R"({"project":"docs","name":"plan.md"})", r.fakes.got["files.stat"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "docs/plan.md: 812 bytes, kind=doc"));
  // One segment is no store path: one true line, no handler call.
  Rig bad;
  bad.callThroughMore("file_stat", R"({"path":"plan.md"})");
  TEST_ASSERT_EQUAL(0, bad.fakes.calls);
  TEST_ASSERT_TRUE_MESSAGE(has(bad.resultBody(), "plan.md is not a path (project/name)"), bad.resultBody().c_str());
}

void test_fetch_url_queues_through_files_fetch_for_the_owners_approval() {
  behindMore("fetch_url", "files_admin");
  Rig r;
  r.fakes.answer["files.fetch"] =
      "queued for download (request 3, policy open). It runs in the background - check files.list shortly";
  r.callThroughMore("fetch_url", R"({"url":"https://example.com/a.pdf","path":"docs/a.pdf"})");
  TEST_ASSERT_EQUAL_STRING(R"({"url":"https://example.com/a.pdf","project":"docs","name":"a.pdf"})",
                           r.fakes.got["files.fetch"].c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(r.resultBody(), "check list_files shortly"), r.resultBody().c_str());
  TEST_ASSERT_FALSE(has(r.resultBody(), "files.list"));
}

void test_media_play_reaches_media_play() {
  behindMore("media_play", "media");
  Rig r;
  r.fakes.answer["media.play"] = R"({"state":"playing","track":"song.wav"})";
  r.callThroughMore("media_play", R"({"track":"song.wav","queue":true})");
  TEST_ASSERT_EQUAL_STRING(R"({"path":"song.wav","queue":true})", r.fakes.got["media.play"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "playing"));
}

// E2-OWN1 (B2a): media_play takes a stored file's path (header sniffed by the device: WAV or MP3); a missing file, a
// file that is not audio the device plays and an unknown /music name are refused with the reason and the formats,
// never answered "playing". media_list shows the store's audio files beside the music folder.
void test_media_play_takes_a_stored_audio_path_and_refuses_what_it_cannot_play() {
  {
    Rig r;
    r.callThroughMore("media_play", R"({"track":"web/tone.mp3"})");
    TEST_ASSERT_EQUAL_STRING(R"({"path":"/mem/files/web/tone.mp3"})", r.fakes.got["media.play"].c_str());
  }
  for (const char* bad : {"web/none.mp3", "notes/list.txt", "missing.mp3", "song.ogg"}) {
    Rig r;
    r.callThroughMore("media_play", std::string(R"({"track":")") + bad + R"("})");
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.fakes.got.count("media.play"), bad);
    TEST_ASSERT_TRUE_MESSAGE(has(r.resultBody(), std::string("not played: ")), r.resultBody().c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(r.resultBody(), "WAV or MP3"), bad);
  }
  Rig r;
  r.callThroughMore("media_play", R"({"track":"song.wav"})");
  TEST_ASSERT_EQUAL_STRING(R"({"path":"song.wav"})", r.fakes.got["media.play"].c_str());
  Rig l;
  l.fakes.answer["media.list"] = R"({"available":["song.wav"],"player":{"state":"idle"}})";
  l.callThroughMore("media_list", "{}");
  TEST_ASSERT_TRUE_MESSAGE(has(l.resultBody(), R"(\"files\":[\"web/tone.mp3\"])"), l.resultBody().c_str());
  TEST_ASSERT_TRUE(has(l.resultBody(), "song.wav"));
}

void test_media_pause_reaches_media_pause() {
  behindMore("media_pause", "media");
  Rig r;
  r.fakes.answer["media.pause"] = R"({"state":"paused"})";
  r.callThroughMore("media_pause", "{}");
  TEST_ASSERT_EQUAL_STRING("{}", r.fakes.got["media.pause"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "paused"));
}

void test_media_stop_reaches_media_stop() {
  behindMore("media_stop", "media");
  Rig r;
  r.fakes.answer["media.stop"] = R"({"state":"stopped"})";
  r.callThroughMore("media_stop", "{}");
  TEST_ASSERT_EQUAL_STRING("{}", r.fakes.got["media.stop"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "stopped"));
}

void test_media_list_reaches_media_list() {
  behindMore("media_list", "media");
  Rig r;
  r.fakes.answer["media.list"] = R"({"available":["song.wav"],"player":{"state":"idle"}})";
  r.callThroughMore("media_list", "{}");
  TEST_ASSERT_EQUAL_STRING("{}", r.fakes.got["media.list"].c_str());
  TEST_ASSERT_TRUE(has(r.resultBody(), "song.wav"));
}

// Lane E2-Z5 G97: engine 1 hid image generation with no image key and the PDF writer with no card (live
// gates: listed the moment they can work); image_generate keeps engine 1's model and describe.
void test_image_and_pdf_are_hidden_until_they_can_work_and_image_keeps_describe_and_model() {
  bool card = false;
  Fakes f;
  f.pictures = orch::AbilityState::NoKey;
  pf::OldHandlers h = f.all();
  h.pdfOpen = [&card] { return card; };
  orch::ToolRegistry reg;
  pf::registerTools(reg, h);
  auto listed = [&reg](const char* n) {
    for (const orch::ToolInfo& t : reg.manifest())
      if (t.name == n) return true;
    return false;
  };
  TEST_ASSERT_FALSE(listed("image_generate"));
  TEST_ASSERT_FALSE(listed("pdf_write"));
  TEST_ASSERT_TRUE(listed("file_stat"));
  const orch::Principal who;
  JsonDocument a;
  deserializeJson(a, R"({"prompt":"a cat","model":"gpt-image-1","describe":true})");
  orch::ToolResult r = reg.dispatch("image_generate", a.as<JsonObjectConst>(), who);
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_EQUAL_STRING(plain::texts::tool_results::kImageNoKey, r.error.c_str());
  TEST_ASSERT_EQUAL_STRING(orch::kToolCodeAccount, r.code.c_str());   // E2-FIX610: a key of the owner's; a card is not
  TEST_ASSERT_EQUAL_STRING("", reg.dispatch("pdf_write", a.as<JsonObjectConst>(), who).code.c_str());
  // Off, paused, not told yet: hidden, and a call by name reads which of them it is.
  const struct { orch::AbilityState s; const char* line; } closed[] = {
      {orch::AbilityState::Off, plain::texts::tool_results::kAbilityOff},
      {orch::AbilityState::Paused, plain::texts::tool_results::kAbilityPaused},
      {orch::AbilityState::NotTold, plain::texts::tool_results::kAbilityNotTold}};
  for (const auto& c : closed) {
    f.pictures = c.s;
    TEST_ASSERT_FALSE(listed("image_generate"));
    TEST_ASSERT_EQUAL_STRING(c.line, reg.dispatch("image_generate", a.as<JsonObjectConst>(), who).error.c_str());
  }
  TEST_ASSERT_EQUAL_MESSAGE(0, f.calls, "nothing was paid for");
  f.pictures = orch::AbilityState::Ok;
  card = true;
  f.made = it::Made();
  f.made.why = "HTTP 401";
  f.made.account = true;
  TEST_ASSERT_EQUAL_STRING(orch::kToolCodeAccount, reg.dispatch("image_generate", a.as<JsonObjectConst>(), who).code.c_str());
  f.made = Fakes::madeAt("images/a-cat.jpg", 1234);
  TEST_ASSERT_TRUE(listed("image_generate"));
  TEST_ASSERT_TRUE(listed("pdf_write"));
  r = reg.dispatch("image_generate", a.as<JsonObjectConst>(), who);
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  TEST_ASSERT_EQUAL_STRING("gpt-image-1", f.asked.model.c_str());   // the adapter turns an ended model into the route's
  TEST_ASSERT_TRUE(f.asked.describe);
}

// Lane E2-Z5 G42: a send with ask true asks for the needs-you state after the turn (Deferred::Ask, which the
// device raises for the owner only, as engine 1's ask); a send without it asks for nothing.
void test_a_send_that_asks_defers_the_needs_you_state() {
  orch::ToolRegistry reg;
  agent::plainsend::SendDeps d;
  d.inTurn = [] { return true; };
  d.target = [](const std::string&, const orch::Principal&, bool) { return std::string("1001"); };
  d.turnChat = [] { return std::string("1001"); };
  d.voiceOn = [] { return true; };
  d.speakerMuted = [] { return false; };
  d.screen = [](const std::string&, std::string&) { return true; };
  d.sendFile = [](const std::string&, const std::string&, const std::string&, const orch::Principal&, bool,
                  const std::string&) { return agent::plainsend::FileSent::Queued; };
  TEST_ASSERT_TRUE(agent::plainsend::registerSendTools(reg, d));
  const orch::Principal who;
  JsonDocument a;
  deserializeJson(a, R"({"kind":"file","path":"notes/plan.md","ask":true})");
  orch::ToolResult r = reg.dispatch("send", a.as<JsonObjectConst>(), who);
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  plain::Deferred k = plain::Deferred::None;
  std::string arg;
  TEST_ASSERT_TRUE(plain::deferredFromCode(r.code, k, arg));
  TEST_ASSERT_TRUE(k == plain::Deferred::Ask);
  deserializeJson(a, R"({"kind":"file","path":"notes/plan.md"})");
  r = reg.dispatch("send", a.as<JsonObjectConst>(), who);
  TEST_ASSERT_TRUE(r.success);
  TEST_ASSERT_FALSE(plain::deferredFromCode(r.code, k, arg));
}

// The two lanes meet (E2-P-OUT1): the path image_generate returns is the path `send` kind file takes; the
// image reaches the person only through send's own delivery (sendFile), never through this lane.
void test_a_generated_image_path_is_accepted_by_send() {
  Rig r;
  r.fakes.made.reach = it::Reach::Send;
  std::vector<std::string> sent;   // project/name -> chat, as send's delivery saw it
  agent::plainsend::SendDeps d;
  d.inTurn = [] { return true; };
  d.target = [](const std::string&, const orch::Principal&, bool) { return std::string("1001"); };
  d.turnChat = [] { return std::string("1001"); };
  d.voiceOn = [] { return true; };
  d.speakerMuted = [] { return false; };
  d.screen = [](const std::string&, std::string&) { return true; };
  d.sendFile = [&sent](const std::string& project, const std::string& name, const std::string& chat,
                       const orch::Principal&, bool photoOnly, const std::string&) {
    sent.push_back(project + "/" + name + " -> " + chat + (photoOnly ? " photo" : " file"));
    return agent::plainsend::FileSent::Queued;
  };
  TEST_ASSERT_TRUE(agent::plainsend::registerSendTools(r.b.reg, d));
  r.b.model.push(sp::call("more", R"({"name":"image_generate","args":{"prompt":"a cat"}})"));
  r.b.model.push(sp::call("send", R"({"kind":"file","path":"images/a-cat.jpg"})"));
  r.b.model.push(sp::say("Here it is."));
  plain::TurnOutcome out;
  TEST_ASSERT_TRUE(r.b.owner("draw a cat and send it", out).ok());
  TEST_ASSERT_EQUAL(3, (int)r.b.model.requests().size());
  TEST_ASSERT_TRUE(has(r.b.model.requests()[1].body, "saved images/a-cat.jpg (1234 bytes, 1024x1024, gpt-image-2)"));
  TEST_ASSERT_EQUAL(1, (int)sent.size());
  TEST_ASSERT_EQUAL_STRING("images/a-cat.jpg -> 1001 file", sent[0].c_str());
  TEST_ASSERT_FALSE(has(r.b.model.requests()[2].body, "is not a path"));
}


// E2-OWN1 (B2b, the device's download path pinned in its source): a file fetched from the web is marked outside
// content on every path that stores it, the plain download (approve, yolo) and the scan's promotion.
void test_every_fetched_file_is_marked_outside() {
  std::FILE* f = std::fopen("src/agent/files_subsystem.cpp", "rb");
  TEST_ASSERT_NOT_NULL(f);
  std::string src;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) src.append(buf, n);
  std::fclose(f);
  const size_t dl = src.find("uint64_t downloadToStore(");
  TEST_ASSERT_TRUE(dl != std::string::npos);
  const size_t end = src.find("\n}\n", dl);
  const std::string body = src.substr(dl, end - dl);
  // E2-OWN1 (review fetch-6): the mark rides the write session, so the index entry is committed marked (one update).
  TEST_ASSERT_TRUE_MESSAGE(body.find("g_w.outside = true;") != std::string::npos, "the plain download marks its session");
  const size_t scan = src.find("void runScanFetch(");
  TEST_ASSERT_TRUE(src.find("g_w.outside = true;", scan) != std::string::npos);
  TEST_ASSERT_TRUE(src.find("e.outside = g_w.outside;") != std::string::npos);
  TEST_ASSERT_TRUE(src.find("markFetched(") == std::string::npos);   // no second, later update
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_image_generate_reaches_image_generate_and_returns_the_stored_path);
  RUN_TEST(test_a_picture_is_paid_for_only_when_it_can_be_kept);
  RUN_TEST(test_no_listing_says_that_a_tool_needs_a_key);
  RUN_TEST(test_pdf_write_reaches_files_pdf_and_never_writes_a_read_only_path);
  RUN_TEST(test_share_file_reaches_files_share);
  RUN_TEST(test_file_stat_reaches_files_stat);
  RUN_TEST(test_fetch_url_queues_through_files_fetch_for_the_owners_approval);
  RUN_TEST(test_media_play_reaches_media_play);
  RUN_TEST(test_media_pause_reaches_media_pause);
  RUN_TEST(test_media_stop_reaches_media_stop);
  RUN_TEST(test_media_list_reaches_media_list);
  RUN_TEST(test_media_play_takes_a_stored_audio_path_and_refuses_what_it_cannot_play);
  RUN_TEST(test_every_fetched_file_is_marked_outside);
  RUN_TEST(test_a_generated_image_path_is_accepted_by_send);
  RUN_TEST(test_a_send_that_asks_defers_the_needs_you_state);
  RUN_TEST(test_image_and_pdf_are_hidden_until_they_can_work_and_image_keeps_describe_and_model);
  return UNITY_END();
}
