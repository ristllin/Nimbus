// test_engine2_alb1 - lane E2-ALB1 part 2, offline (scripted provider, no model call, no network): an instance that never
// ran the earlier engine never tells its assistant that "the earlier engine" answered something. E2-LIVE610 saw
// "[device] 1 turn between ... was answered by the earlier engine", followed by the spending warning, after a restart of a
// new instance. Each case builds that state through the REAL route (engine2Route.say, the rig's idle ticks, the day
// stream, the import of the next start), as main.cpp wires it:
//   (a) a line the instance wrote itself (the spending warning, a command's answer), then a restart;
//   (b) a person's message a device line answered (the head's provider is parked), as the very first message and after a turn;
//   (c) an instance that DID run the earlier engine keeps its line, for that engine's turns only;
//   (d) lane E2-SML3: the same after a /clear: what was held since comes in, what was held before does not.
#include <cstdlib>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "nimbus/orch/turn_spend.h"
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
    o.key = [] { return std::string("sk-fake-e2alb1"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.transport = &model;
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
  // The conversation rows of the instance's day stream, oldest first.
  std::vector<nimbus::orch::EpisodicMessage> rows() {
    nimbus::orch::MsgQuery q;
    q.sessionId = nimbusd::kWebChatId;
    q.haveKind = true;
    q.kind = nimbus::orch::MsgKind::Message;
    q.limit = 200;
    std::vector<nimbus::orch::EpisodicMessage> out = rig->episodic().query(q, nullptr);
    std::reverse(out.begin(), out.end());
    return out;
  }
  // A row as the earlier engine's build stored it: never through this build's writer.
  void earlierRow(const char* role, const std::string& text, const std::string& tags) {
    nimbus::orch::EpisodicMessage m;
    char id[16];
    std::snprintf(id, sizeof id, "m%08x", ++earlierId);
    m.id = id;
    m.sessionId = nimbusd::kWebChatId;
    m.kind = nimbus::orch::MsgKind::Message;
    m.role = role;
    m.text = text;
    m.tags = tags;
    m.tsHours = 498500;
    rig->episodic().addMessage(m);
  }
  unsigned earlierId = 0;
};

const char kEarlier[] = "by the earlier engine";   // the import's words (two tool descriptions name that engine too)

// The instance's own words (a warning, a command's answer) are no turn of anyone.
void caseOwnLines(ndtest::Ctx& c) {
  std::printf("  (a) lines the instance wrote itself, then a restart\n");
  const std::string dir = ndtest::scratchDir("e2alb1own");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  in.model.push(sp::say("Hello."));
  in.route.say(nimbusd::kWebChatId, "hi", {});
  in.rig->spendCeiling().setLimitMicro(1000000);   // 1 USD
  nimbus::orch::TurnSpend spent;
  nimbus::orch::TokenUsage u;
  u.promptTokens = 440000;   // Sonnet: 0.88 USD, past the warning
  u.responses = 1;
  spent.add("anthropic", "claude-sonnet-5-5", u);
  in.rig->spendCeiling().commit(spent, true);
  const size_t rowsBefore = in.rows().size();
  in.rig->spendTick();
  c.ok(in.rows().size() > rowsBefore, "the spending warning is in the day stream");
  const std::string warning = in.rows().back().text;
  in.route.say(nimbusd::kWebChatId, "/help", {});
  const std::string help = in.rows().back().text;
  c.ok(help != warning && !help.empty(), "...and the answer to /help");
  in.host.reset();
  c.eq(in.start(), "", "a restart");
  in.model.push(sp::say("Fine."));
  in.route.say(nimbusd::kWebChatId, "how are you?", {});
  const std::string body = in.model.last().body;
  c.ok(!has(body, kEarlier), "the assistant is not told of an earlier engine");
  c.eqi((long)in.host->binding()->migration().imported, 0, "...and the import took nothing");
  c.ok(!has(body, "\"" + warning.substr(0, 24)), "the warning is not the assistant's own words");
  c.eqi((long)countOf(body, "Hello."), 1, "the conversation is there once");
  in.host.reset();
  ndtest::rmTree(dir);
}

// A person's message with no turn: it joins the conversation at the next start, as his message and nothing else.
void caseHeld(ndtest::Ctx& c, bool first) {
  std::printf("  (b) a message a device line answered, %s\n", first ? "the instance's very first" : "after a turn");
  const std::string dir = ndtest::scratchDir("e2alb1held");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  if (!first) {
    in.model.push(sp::say("Hello."));
    in.route.say(nimbusd::kWebChatId, "hi", {});
  }
  nimbus::orch::providerPark().pause("anthropic", nimbus::orch::kPauseOwner);
  in.route.say(nimbusd::kWebChatId, "buy two lemons", {});
  in.photos(nimbusd::kWebChatId, "and this jar", 'h', 1);
  nimbus::orch::providerPark().resume("anthropic", nimbus::orch::kPauseOwner);
  in.host.reset();
  c.eq(in.start(), "", "a restart");
  in.model.push(sp::say("Lemons."));
  in.route.say(nimbusd::kWebChatId, "what did I ask for?", {});
  const std::string body = in.model.last().body;
  c.ok(!has(body, kEarlier), "the assistant is not told of an earlier engine");
  c.eqi((long)countOf(body, "buy two lemons"), 1, "the message is in the conversation once");
  c.ok(has(body, "and this jar"), "...and the photo message");
  in.host.reset();
  c.eq(in.start(), "", "one more restart");
  c.eqi((long)in.host->binding()->migration().imported, 0, "...takes nothing more");
  in.host.reset();
  ndtest::rmTree(dir);
}

// An instance that came from the earlier engine: its line stays, and counts that engine's turns alone.
void caseCameFromEarlier(ndtest::Ctx& c) {
  std::printf("  (c) an instance that ran the earlier engine\n");
  const std::string dir = ndtest::scratchDir("e2alb1came");
  {
    Instance old(dir);
    for (int i = 0; i < 3; ++i) {   // rows as hosted engine 1 wrote them (rig.h captureOwnerRow, captureAssistantRow)
      old.earlierRow("user", "old question " + std::to_string(i), "");
      old.earlierRow("assistant", "old answer " + std::to_string(i), "out:reply,turn:m0000000" + std::to_string(2 * i + 1));
    }
  }
  Instance in(dir);   // the update: its row numbers go on after the old ones
  c.eq(in.start(), "", "the first engine-2 start");
  nimbus::orch::providerPark().pause("anthropic", nimbus::orch::kPauseOwner);
  in.route.say(nimbusd::kWebChatId, "a held message", {});
  nimbus::orch::providerPark().resume("anthropic", nimbus::orch::kPauseOwner);
  in.host.reset();
  c.eq(in.start(), "", "a restart");
  in.model.push(sp::say("Three."));
  in.route.say(nimbusd::kWebChatId, "how many questions?", {});
  const std::string body = in.model.last().body;
  c.eqi((long)countOf(body, "[device] 3 turns between "), 1, "its three turns are named");
  c.eqi((long)countOf(body, "were answered by the earlier engine; their tool work is not shown."), 1, "...as the earlier engine's");
  c.eqi((long)countOf(body, kEarlier), 1, "...and nothing else is");
  c.eqi((long)countOf(body, "a held message"), 1, "the held message is there once");
  in.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-SML3 (item 32): after a /clear a held message comes into the conversation that /clear started, at the next start;
// what was held before it never does, the next /clear's own start included (its row is written before it).
void caseHeldAfterClear(ndtest::Ctx& c) {
  std::printf("  (d) messages a device line answered, around two /clears\n");
  const std::string dir = ndtest::scratchDir("e2alb1clear");
  Instance in(dir);
  c.eq(in.start(), "", "the host starts");
  in.model.push(sp::say("Hello."));
  in.route.say(nimbusd::kWebChatId, "hi", {});
  const auto held = [&in](const char* text) {
    nimbus::orch::providerPark().pause("anthropic", nimbus::orch::kPauseOwner);
    in.route.say(nimbusd::kWebChatId, text, {});
    nimbus::orch::providerPark().resume("anthropic", nimbus::orch::kPauseOwner);
  };
  for (const char* text : {"call the plumber", "buy two lemons"}) {
    held(text);
    c.eq(in.host->clearCommand("yes"), nimbusd::kClearDoneLine, "/clear");
    c.eqi((long)in.host->binding()->migration().imported, 0, "...and its conversation starts empty");
  }
  held("feed the cat");
  in.host.reset();
  c.eq(in.start(), "", "a restart");
  c.eqi((long)in.host->binding()->migration().imported, 1, "...takes the one message held since");
  in.model.push(sp::say("The cat."));
  in.route.say(nimbusd::kWebChatId, "what did I ask for?", {});
  const std::string body = in.model.last().body;
  c.eqi((long)countOf(body, "feed the cat"), 1, "it is in the conversation once");
  c.ok(!has(body, "call the plumber") && !has(body, "buy two lemons") && !has(body, kEarlier), "nothing of the cleared ones is");
  in.host.reset();
  c.eq(in.start(), "", "one more restart");
  c.eqi((long)in.host->binding()->migration().imported, 0, "...takes nothing more");
  in.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_alb1\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseOwnLines(c);
  caseHeld(c, true);
  caseHeld(c, false);
  caseCameFromEarlier(c);
  caseHeldAfterClear(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
