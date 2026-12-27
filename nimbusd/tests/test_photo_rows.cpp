// test_photo_rows - lane E2-HST1 (a finding of E2-MOV1's review), offline (scripted provider, no network, no key is real):
// a message that brings photos leaves its own row in the instance's day stream, the words with it, as a message without
// photos does. Red before: only the photos' rows were written, so the page's history had no bubble for the message, and
// the release before engine 2 did not know the words after a way back.
//   (a) one photo, an album, a photo without words, a photo that could not be fetched: the row's words, its labels in
//       the form the page and the release before read ("[image k/N ref=<16 hex>]", never "the photo itself is in this
//       message"), the photos named by the row's att: tag, its reply tied to it;
//   (b) the same from Telegram's update to the row: an album is one row, a file and a voice note leave the words;
//   (c) the page's history, engine 2's search, a second start: once each;
//   (d) the way back: engine 1 over the same volume answers with the words in its request, each photo once.
#include <cstdlib>
#include <string>
#include <vector>

#include "../../test/support/fake_http.h"
#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "test_util.h"
#include "tg_inbound.h"
#include "web_api.h"

namespace sp = harness_test::scripted;
namespace o = nimbus::orch;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
size_t countOf(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
  return n;
}

const char kTg[] = "1001";

std::string jpeg(char fill) {
  std::string b("\xFF\xD8\xFF\xE0", 4);
  b.resize(2000, fill);
  return b;
}
nimbusd::PhotoIn photo(char fill) {
  nimbusd::PhotoIn p;
  p.bytes = std::make_shared<const std::string>(jpeg(fill));
  return p;
}
std::string label(int k, int n, char fill) {
  return "[image " + std::to_string(k) + "/" + std::to_string(n) + " ref=" + o::blobHash(jpeg(fill)) + "]";
}

struct Instance {
  std::string dir;
  nimbusd::Config cfg;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::Engine2Route route;

  explicit Instance(const std::string& d) : dir(d) {
    setenv("NIMBUSD_TG_CHAT_ID", kTg, 1);   // the legacy seed: an owner Telegram chat on the allowlist
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    rig.reset(new nimbusd::NimbusdRig(cfg, opt));
  }
  std::string start() {   // as main.cpp's startEngine2 wires the parts this path reads
    nimbusd::Engine2Options e;
    e.dataDir = dir;
    e.files = &rig->files();
    e.head = [] { return std::string("anthropic"); };
    e.model = [] { return std::string("claude-haiku-5-5"); };
    e.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    e.key = [] { return std::string("sk-fake-photorows"); };
    e.utcOffsetMin = [](uint32_t) { return 0; };
    e.dayStartMin = [] { return uint16_t(240); };
    e.deliver = [](const std::string&, const std::string&) {};
    e.transport = &model;
    e.photoDir = rig->photoDir();
    e.chatId = nimbusd::kWebChatId;
    nimbusd::NimbusdRig* r = rig.get();
    e.oldRows = [r](const o::MsgQuery& q, o::EpiQueryInfo& info) {
      o::MsgQuery owner = q;
      owner.sessionId.clear();
      owner.sessionAllow = {nimbusd::kWebChatId, kTg};
      return r->episodic().query(owner, &info);
    };
    e.oldFold = [r] { return r->foldState(nimbusd::kWebChatId); };
    e.roleOf = [r](const std::string& chat) { return r->telegramAccess().roleOf(chat); };
    e.captureRow = [r](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      return r->captureEngine2Row(chat, role, text, tags);
    };
    host.reset(new nimbusd::Engine2Host(e));
    const std::string why = host->start();
    route = nimbusd::engine2Route(*rig, *host, [](const std::string&, const std::string&) {});
    return why;
  }
  void say(const std::string& chat, const std::string& text, const std::vector<nimbusd::PhotoIn>& in) {
    model.push(sp::say("Understood."));
    route.say(chat, text, in);
  }
  // The person's message rows, oldest first (the photos' own rows are not among them).
  std::vector<o::EpisodicMessage> said() const { return rows("user"); }
  std::vector<o::EpisodicMessage> rows(const std::string& role) const {
    o::MsgQuery q;
    q.sessionAllow = {nimbusd::kWebChatId, kTg};
    q.limit = 200;
    std::vector<o::EpisodicMessage> out;
    for (const auto& m : rig->episodic().query(q, nullptr))
      if (m.kind == o::MsgKind::Message && m.role == role) out.insert(out.begin(), m);
    return out;
  }
  o::EpisodicMessage last() const {
    const auto all = said();
    return all.empty() ? o::EpisodicMessage() : all.back();
  }
};

std::string tagsOf(const o::EpisodicMessage& m) { return "," + m.tags + ","; }

void caseRows(ndtest::Ctx& c) {
  std::printf("  (a) the message's row\n");
  const std::string dir = ndtest::scratchDir("photorows-a");
  ndtest::rmTree(dir);
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  in.say(kTg, "the red valve", {photo('a')});
  c.eqi((long)in.said().size(), 1, "one photo: one row of the message");
  c.eq(in.last().text, label(1, 1, 'a') + "\n\nThey wrote: the red valve", "the label and the words");
  c.ok(has(tagsOf(in.last()), ",att:" + o::blobHash(jpeg('a')) + ","), "it names its photo: " + in.last().tags);
  c.ok(has(tagsOf(in.last()), ",e2,"), "engine 2's, so its import never takes it");
  c.ok(!in.rows("assistant").empty() && has(tagsOf(in.rows("assistant").back()), ",turn:" + in.last().id + ","), "and the reply is tied to it");
  in.say(nimbusd::kWebChatId, "two jars", {photo('b'), photo('c')});
  c.eqi((long)in.said().size(), 2, "an album: one row");
  c.ok(has(in.last().text, label(1, 2, 'b') + "\n\nThey wrote: two jars") && has(in.last().text, label(2, 2, 'c')), "both labels, the words once: " + in.last().text);
  c.ok(has(tagsOf(in.last()), ",att:" + o::blobHash(jpeg('b')) + "." + o::blobHash(jpeg('c')) + ","), "it names both");
  in.say(kTg, "", {photo('d')});
  c.eq(in.last().text, label(1, 1, 'd'), "no words: the label alone");
  std::string texts;
  for (const auto& m : in.said()) texts += m.text + "\n";
  c.ok(in.said().size() == 3 && !has(texts, "attached"), "no row says that a photo is attached");
  nimbusd::PhotoIn gone;
  gone.why = "the download failed";
  in.say(kTg, "the boiler plate", {gone});
  c.eq(in.last().text, "[image 1/1] (could not be fetched: the download failed)\n\nThey wrote: the boiler plate", "a photo that did not come: why, and the words");
  c.ok(!has(tagsOf(in.last()), ",att:"), "and no photo named");
  in.say(kTg, "plain words", {});
  c.ok(in.last().text == "plain words" && !has(tagsOf(in.last()), ",att:"), "a message without photos: as it was");
  c.eqi((long)in.said().size(), 5, "five messages, five rows");
  in.host.reset();
  ndtest::rmTree(dir);
}

nimbus::tg::Update update(int id, nimbus::tg::Attachment::Kind kind, const std::string& words, const std::string& group = "") {
  nimbus::tg::Update u;
  u.updateId = id;
  u.chatId = kTg;
  u.from = "Ann";
  u.text = words;
  u.mediaGroupId = group;
  u.attachment.kind = kind;
  if (kind != nimbus::tg::Attachment::Kind::None) u.attachment.fileId = std::string(1, char('a' + id));
  return u;
}

void caseTelegram(ndtest::Ctx& c) {
  std::printf("  (b) from Telegram's update to the row\n");
  using K = nimbus::tg::Attachment::Kind;
  const std::string dir = ndtest::scratchDir("photorows-b");
  ndtest::rmTree(dir);
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  nimbusd::TgInboundIo io;
  io.send = [](const std::string&, const std::string&) {};
  io.fetchFile = [](const std::string& id, std::string& bytes, std::string&) {
    bytes = jpeg(id[0]);
    return true;
  };
  io.turn = [&in](const std::string& chat, const std::string& text) { in.say(chat, text, {}); };
  io.photoTurn = [&in](const std::string& chat, const std::string& text, const std::vector<nimbusd::PhotoIn>& p) { in.say(chat, text, p); };
  const auto serve = [&](const std::vector<nimbus::tg::Update>& ups) {
    (void)nimbusd::routeTelegramUpdates(ups, in.rig->telegramAccess(), io, nimbusd::vclock::now());
  };
  serve({update(1, K::Photo, "the boiler plate")});
  c.eq(in.last().text, label(1, 1, 'b') + "\n\nThey wrote: the boiler plate", "a photo with words");
  serve({update(2, K::Photo, "", "g1"), update(3, K::Photo, "three doors", "g1"), update(4, K::Photo, "", "g1")});
  c.eqi((long)in.said().size(), 2, "an album is one row");
  c.eqi((long)countOf(in.last().text, "They wrote: three doors"), 1, "its words once: " + in.last().text);
  c.eqi((long)countOf(in.last().text, "[image "), 3, "its three labels");
  serve({update(5, K::Document, "the contract")});
  c.ok(has(in.last().text, "the contract") && in.said().size() == 3, "a file with words leaves them");
  serve({update(6, K::Voice, "what I said")});
  c.ok(has(in.last().text, "what I said") && in.said().size() == 4, "a voice note with words leaves them");
  in.host.reset();
  ndtest::rmTree(dir);
}

void casePageSearchRestart(ndtest::Ctx& c) {
  std::printf("  (c) the page's history, the search, a second start\n");
  const std::string dir = ndtest::scratchDir("photorows-c");
  ndtest::rmTree(dir);
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  in.say(kTg, "CAPTIONWORD the boiler plate", {photo('a')});
  nimbusd::ReplyBuffer replies;
  nimbusd::EngineThread eng(in.rig.get());
  nimbusd::WebApi api(in.rig.get(), &eng, &replies);
  eng.start();
  nimbusd::ApiResp page;
  c.ok(api.handle("GET", "/api/mem/episodic?limit=200", "", page), "the page's history answers");
  eng.stop();
  JsonDocument d;
  c.ok(deserializeJson(d, page.body) == DeserializationError::Ok, "with JSON");
  int bubbles = 0;
  for (JsonObjectConst m : d["messages"].as<JsonArrayConst>())
    bubbles += std::string(m["role"] | "") == "user" && std::string(m["kind"] | "") == "message" && has(m["text"] | "", "CAPTIONWORD the boiler plate");
  c.eqi(bubbles, 1, "one bubble with the words");
  // What a search in a turn of the web chat brought: the last tool result of the request after it.
  const auto found = [&in] {
    in.model.push(sp::call("search", R"({"query":"CAPTIONWORD"})"));
    in.model.push(sp::say("Found."));
    in.route.say(nimbusd::kWebChatId, "search it", {});
    const std::string body = in.model.last().body;
    const size_t at = body.rfind("tool_result");
    return at == std::string::npos ? std::string() : body.substr(at);
  };
  const std::string first = found();
  c.eqi((long)countOf(first, "CAPTIONWORD the boiler plate"), 1, "the search finds it once: " + first);
  in.host.reset();
  c.eq(in.start(), "", "a second start");
  c.eqi((long)in.host->binding()->migration().imported, 0, "its import takes nothing");
  in.say(nimbusd::kWebChatId, "and now?", {});
  c.eqi((long)countOf(in.model.last().body, "\\n\\nThey wrote: CAPTIONWORD the boiler plate"), 1, "the words are in the conversation once");
  c.eqi((long)countOf(found(), "CAPTIONWORD the boiler plate"), 1, "and found once");
  in.host.reset();
  ndtest::rmTree(dir);
}

void caseWayBack(ndtest::Ctx& c) {
  std::printf("  (d) the way back to engine 1\n");
  const std::string dir = ndtest::scratchDir("photorows-d");
  ndtest::rmTree(dir);
  {
    Instance in(dir);
    c.eq(in.start(), "", "the host starts");
    in.say(nimbusd::kWebChatId, "NEWCAPTION the boiler plate", {photo('a')});
    in.say(nimbusd::kWebChatId, "ALBUMWORDS", {photo('b'), photo('c')});
    in.host.reset();
  }
  setenv("ANTHROPIC_API_KEY", "sk-ant-fake-photorows", 1);
  harness_test::FakeHttpTransport tx;
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  nimbusd::NimbusdRig old(cfg, opt, &tx);
  (void)old.say(nimbusd::kWebChatId, "Which pictures?");
  unsetenv("ANTHROPIC_API_KEY");
  std::string body;
  for (const auto& r : tx.seen)
    if (has(r.body, "Which pictures?")) body = r.body;
  c.ok(!body.empty(), "engine 1 asks its model");
  c.eqi((long)countOf(body, "NEWCAPTION the boiler plate"), 1, "with the photo's words");
  c.eqi((long)countOf(body, "ALBUMWORDS"), 1, "and the album's");
  for (char f : {'a', 'b', 'c'}) c.eqi((long)countOf(body, "ref=" + o::blobHash(jpeg(f))), 1, "each photo once");
  c.ok(!has(body, "the photo itself is in this message"), "and none is said to be in the message");
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("=== the rows of messages with photos ===\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "CUMULO_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseRows(c);
  caseTelegram(c);
  casePageSearchRestart(c);
  caseWayBack(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
