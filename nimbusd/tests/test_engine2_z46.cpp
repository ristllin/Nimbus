// test_engine2_z46 - lane E2-Z46, offline (scripted provider, no model call, no network): engine 2 never imports its
// own photo rows as the earlier engine's. Through the REAL route (engine2Route.say with photos: the channel's offer,
// the rows in the instance's day stream, engine 2's import over that store), as main.cpp wires it.
//   (a) photos on the web route and on an owner's Telegram chat, then a model change, then a restart: no import
//       note, no "(kept; view id=" line, each photo once in the conversation, and the photo rows carry "e2";
//   (b) a photo message the park holds keeps its rows untagged, so it joins the conversation once at the next start.
#include <cstdlib>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "tg_inbound.h"   // fetchTgFile (E2-ALB1)
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
size_t countOf(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
  return n;
}

const char kTg[] = "1001";

struct Instance {
  std::string dir;
  nimbusd::Config cfg;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::string head = "claude-haiku-5-5";
  std::function<bool()> pausedFn;   // E2-Z48: the instance's ceiling (null: never)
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
  // The host as main.cpp's startEngine2 and bindEngine2Parts wire the parts this path reads.
  std::string start() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &rig->files();
    o.head = [] { return std::string("anthropic"); };
    o.model = [this] { return head; };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z46"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.transport = &model;
    o.paused = pausedFn;
    o.photoDir = rig->photoDir();
    o.chatId = nimbusd::kWebChatId;
    nimbusd::NimbusdRig* r = rig.get();
    o.oldRows = [r](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
      nimbus::orch::MsgQuery owner = q;
      owner.sessionId.clear();
      owner.sessionAllow = {nimbusd::kWebChatId, kTg};
      return r->episodic().query(owner, &info);
    };
    o.oldFold = [r] { return r->foldState(nimbusd::kWebChatId); };
    o.roleOf = [r](const std::string& chat) { return r->telegramAccess().roleOf(chat); };
    o.captureRow = [r](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      return r->captureEngine2Row(chat, role, text, tags);
    };
    host.reset(new nimbusd::Engine2Host(o));
    const std::string why = host->start();
    route = nimbusd::engine2Route(*rig, *host, [](const std::string&, const std::string&) {});
    return why;
  }
  void photos(const std::string& chat, const std::string& text, char series, int n) {
    std::vector<nimbusd::PhotoIn> in;
    for (int i = 0; i < n; ++i) {
      nimbusd::PhotoIn p;
      std::string b("\xFF\xD8\xFF\xE0", 4);
      b.resize(2000, char(series + i));
      p.bytes = std::make_shared<const std::string>(b);
      in.push_back(p);
    }
    route.say(chat, text, in);
  }
  // Every photo row in the instance's day stream, with its tags.
  std::vector<nimbus::orch::EpisodicMessage> photoRows() {
    nimbus::orch::MsgQuery q;
    q.sessionAllow = {nimbusd::kWebChatId, kTg};
    q.limit = 200;
    std::vector<nimbus::orch::EpisodicMessage> out;
    for (const auto& m : rig->episodic().query(q, nullptr))
      if (m.kind == nimbus::orch::MsgKind::Image) out.push_back(m);
    return out;
  }
};

void caseRoutes(ndtest::Ctx& c) {
  std::printf("  (a) web and Telegram photos, a model change, a restart\n");
  const std::string dir = ndtest::scratchDir("e2z46routes");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  in.model.push(sp::say("Two jars on the web."));
  in.photos(nimbusd::kWebChatId, "two jars", 'a', 2);
  c.ok(!has(in.model.last().body, "answered by the earlier engine"), "the web photo turn has no import note");
  in.model.push(sp::say("One jar on Telegram."));
  in.photos(kTg, "one jar", 'k', 1);
  c.ok(!has(in.model.last().body, "answered by the earlier engine"), "the Telegram photo turn has no import note");
  const auto rows = in.photoRows();
  bool tagged = rows.size() == 3;
  for (const auto& m : rows) tagged = tagged && has("," + m.tags + ",", ",e2,");
  c.ok(tagged, "the three photo rows carry e2 (" + std::to_string(rows.size()) + " rows)");
  // A model change boots the owner's chat again (an import runs); then a restart.
  in.head = "claude-sonnet-5-5";
  in.model.push(sp::say("Still two and one."));
  in.route.say(nimbusd::kWebChatId, "how many jars?", {});
  std::string body = in.model.last().body;
  c.ok(!has(body, "(kept; view id=") && !has(body, "answered by the earlier engine"),
       "after a model change no photo comes back as a kept line");
  c.eqi((long)in.host->binding()->migration().imported, 0, "...and the import took nothing");
  in.host.reset();
  c.eq(in.start(), "", "a restart");
  c.eqi((long)in.host->binding()->migration().imported, 0, "the restart's import takes nothing");
  in.model.push(sp::say("Three jars in all."));
  in.route.say(nimbusd::kWebChatId, "and in all?", {});
  body = in.model.last().body;
  c.ok(!has(body, "(kept; view id=") && !has(body, "answered by the earlier engine"), "...and no kept line after it");
  // Each photo at most once (an attached album's message names only its first photo by ref: item 4 of the lane).
  for (const auto& m : rows) {
    const std::string ref = m.text.substr(m.text.find("ref=") + 4, 16);
    std::printf("    ref %s: %zu in the request\n", ref.c_str(), countOf(body, "ref=" + ref + "]"));
    c.ok(countOf(body, "ref=" + ref + "]") <= 1, "photo " + ref + " is never in the conversation twice");
  }
  in.host.reset();
  ndtest::rmTree(dir);
}

void caseHeld(ndtest::Ctx& c) {
  std::printf("  (b) a photo message the park holds\n");
  const std::string dir = ndtest::scratchDir("e2z46held");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  nimbus::orch::providerPark().pause("anthropic", nimbus::orch::kPauseOwner);   // the head is held
  const size_t before = in.model.requests().size();
  in.photos(nimbusd::kWebChatId, "a held jar", 'p', 1);
  c.ok(in.model.requests().size() == before, "the held message sends no request");
  const auto rows = in.photoRows();
  c.ok(rows.size() == 1 && !has("," + rows[0].tags + ",", ",e2,"), "its photo row is untagged (the import takes it)");
  nimbus::orch::providerPark().resume("anthropic", nimbus::orch::kPauseOwner);
  in.host.reset();
  c.eq(in.start(), "", "the next start");
  c.ok(in.host->binding()->migration().imported >= 1, "the held photo joins the conversation through the import");
  in.model.push(sp::say("One jar."));
  in.route.say(nimbusd::kWebChatId, "what did I send?", {});
  const std::string ref = rows.empty() ? std::string("x") : rows[0].text.substr(rows[0].text.find("ref=") + 4, 16);
  c.eqi((long)countOf(in.model.last().body, "ref=" + ref + "]"), 1, "...once");
  in.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-Z48 (claim 27): a photo sent while paid calls are paused joins the conversation once after the ceiling is
// lifted, even when a later engine-2 turn ran before the next start.
void casePaused(ndtest::Ctx& c) {
  std::printf("  (c) a photo message while paid calls are paused\n");
  const std::string dir = ndtest::scratchDir("e2z48paused");
  Instance in(dir);
  bool paused = false;
  c.eq(in.start(), "", "the host starts");
  in.host.reset();
  // A host whose ceiling is reached: the same wiring with `paused`.
  in.pausedFn = [&paused] { return paused; };
  c.eq(in.start(), "", "the host starts with the ceiling hook");
  paused = true;
  const size_t before = in.model.requests().size();
  in.photos(nimbusd::kWebChatId, "a paused jar", 'u', 1);
  c.ok(in.model.requests().size() == before, "no request past the ceiling");
  paused = false;
  in.model.push(sp::say("Hi."));
  in.route.say(nimbusd::kWebChatId, "hi", {});
  in.host.reset();
  c.eq(in.start(), "", "the next start");
  c.ok(in.host->binding()->migration().imported >= 1, "the paused photo message is imported");
  in.model.push(sp::say("One jar."));
  in.route.say(nimbusd::kWebChatId, "what did I send?", {});
  const auto rows = in.photoRows();
  const std::string ref = rows.empty() ? std::string("x") : rows[0].text.substr(rows[0].text.find("ref=") + 4, 16);
  c.eqi((long)countOf(in.model.last().body, "ref=" + ref + "]"), 1, "...once");
  in.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-ALB1 (list item 24): a picture the instance refused (over 512 KB, no picture by its bytes, an animated GIF, past
// the message's 2 MB) sends its line only. The line says that the picture was not shown, why, and what the person can do,
// and no image part goes with it. Red before: "(not read: too large)", from which gpt-5.6-luna named a number after 11 rounds.
void caseRefused(ndtest::Ctx& c) {
  std::printf("  (d) a refused picture says it was not shown\n");
  const std::string dir = ndtest::scratchDir("e2alb1refused");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  const std::string jpeg("\xFF\xD8\xFF\xE0", 4);
  std::string big = jpeg, odd = "%PDF-1.7", anim("GIF89a\x21\xF9\x04", 9);
  big.resize(512 * 1024 + 1, 'b');
  odd.resize(900, 'o');
  anim += std::string(6, '\0') + std::string("\x21\xF9\x04", 3);
  const std::string kb = std::to_string(nimbus::orch::kImagePartBytes / 1024);
  const std::pair<std::string, std::string> cases[] = {{big, "is over " + kb + " KB, the most the device takes"},
                                                       {odd, "is no JPEG, PNG, WebP or GIF"},
                                                       {anim, "is an animated GIF"}};
  for (const auto& k : cases) {
    nimbusd::PhotoIn p;
    p.bytes = std::make_shared<const std::string>(k.first);
    in.model.push(sp::say("I did not see it."));
    in.route.say(nimbusd::kWebChatId, "which number?", {p});
    const std::string body = in.model.last().body;
    c.ok(has(body, "(not shown to you: this picture " + k.second + ". The person can send "), "its line: " + k.second);
    c.ok(!has(body, "(not read: ") && !has(body, "\"type\":\"image\""), "...no older words, no image part");
  }
  // Over the limit by Telegram's own size: refused before any byte came (tg_inbound.h fetchTgFile over the daemon's
  // fetch). Red before: "(could not be fetched: too large)".
  {
    nimbus::tg::Attachment a;
    a.kind = nimbus::tg::Attachment::Kind::Photo;
    a.fileId = "f1";
    nimbusd::TgInboundIo io;
    io.fetchFile = [](const std::string&, std::string&, std::string& err) {
      err = nimbus::orch::kMediaTooLarge;
      return false;
    };
    in.model.push(sp::say("I did not see it."));
    in.route.say(nimbusd::kWebChatId, "which number?", {nimbusd::fetchTgFile(a, io.fetchFile)});
    const std::string body = in.model.last().body;
    c.ok(has(body, "(not shown to you: this picture is over " + kb + " KB, the most the device takes. The person can send it as a photo, "
                   "not as a file, or a smaller one)"), "a picture refused before its download says the same");
    c.ok(!has(body, "could not be fetched"), "...and not the older words");
  }
  // Five of 512 KB: the fifth is past the message's 2 MB, the other four are shown.
  std::vector<nimbusd::PhotoIn> five;
  for (int i = 0; i < 5; ++i) {
    std::string b = jpeg;
    b.resize(512 * 1024, char('1' + i));
    nimbusd::PhotoIn p;
    p.bytes = std::make_shared<const std::string>(b);
    five.push_back(p);
  }
  in.model.push(sp::say("Four of five."));
  in.route.say(nimbusd::kWebChatId, "five", five);
  c.eqi((long)countOf(in.model.last().body, "this picture is past the 2 MB one message can show"), 1,
        "the fifth of an album says it did not fit");
  in.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z46\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseRoutes(c);
  caseHeld(c);
  casePaused(c);
  caseRefused(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
