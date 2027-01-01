// test_engine2_rep3 - lane E2-REP3, offline: what the hosted daemon's engine 2 lacked beside the device, each
// through the device's binding and the scripted provider (no model call, no Telegram):
//   (1) the instance's connectors ride a direct Anthropic head's request (the device's provider-side attach);
//   (2) send: a second message to this chat, a stored file and a photo to Telegram, a voice note as text;
//   (3) the docs group (docs_list, docs_search, docs_read) and device_status, which names the instance's truth;
//   (4) the monthly ceiling is checked before each request of a turn with the spend of its earlier requests;
//   (5) on its own provider key the instance says in /api/state that members are not moderated;
// and the review's findings (24 Nov): (A) a member cannot list, change or delete the owner's schedule or set a
// wake-up (the released engine's rules and lines), the owner still can; (B) a head change keeps the owner's turns
// held in RAM (the chat stays on its earlier model and says so); (C) a refused key parks the head: the next
// message sends no request; (D) lane E2-SML3: nothing lets go of an open conversation while the volume refuses its items.
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "nimbus/orch/provider_park.h"
#include "daemon_http.h"
#include "engine2_route.h"
#include "http_control.h"
#include "reply_buffer.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

struct Out {
  std::string chat, text;
};
struct Upload {
  std::string chat, kind, name, bytes, caption;
};

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<Out> sent;
  std::vector<Upload> uploads;
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::Engine2Options o;
  std::string headModel = "claude-haiku-5-5";   // the head of a case that changes it

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-rep3"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string& chat, const std::string& text) { sent.push_back({chat, text}); };
    o.transport = &model;
    o.send.allowed = [](const std::string& chat) { return chat == "555" || chat == "556"; };
    o.send.ownerChat = [] { return std::string("555"); };
    o.send.media = [this](const std::string& chat, const std::string& kind, const std::string& name,
                          const std::string& bytes, const std::string& caption) {
      uploads.push_back({chat, kind, name, bytes, caption});
      return chat == "556" ? nimbus::net::TgSend::Unconfirmed : telegram;   // 556: its answer is lost
    };
  }
  nimbus::net::TgSend telegram = nimbus::net::TgSend::Ok;   // what it answers to any other upload
  std::string start() {
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
  // The body of request i (0-based).
  std::string body(size_t i) const { return i < model.requests().size() ? model.requests()[i].body : std::string(); }
};

void caseConnectors(ndtest::Ctx& c) {
  std::printf("  (1) the instance's connectors on a direct head\n");
  const std::string dir = ndtest::scratchDir("e2rep3conn");
  Host h(dir);
  h.o.connectors = [] {
    nimbus::orch::ConnectorInfo ci;
    ci.name = ci.type = "docs";
    ci.prov = "anthropic";
    ci.kind = "mcp";
    ci.url = "https://mcp.docs.example.test/mcp";
    ci.enabled = true;
    return std::vector<nimbus::orch::ConnectorInfo>{ci};
  };
  h.o.bearer = [](const nimbus::orch::ConnectorInfo&) { return std::string("tok-docs"); };
  h.model.push(sp::say("Hi."));
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "hello", "web");
  const std::string b = h.body(0);
  c.ok(has(b, "\"mcp_servers\"") && has(b, "https://mcp.docs.example.test/mcp") && has(b, "mcp_toolset"),
       "the owner's Anthropic tool server rides the head's request with its toolset");
  c.ok(has(b, "tok-docs"), "...with its stored bearer");
  ndtest::rmTree(dir);
}

void caseSend(ndtest::Ctx& c) {
  std::printf("  (2) send\n");
  const std::string dir = ndtest::scratchDir("e2rep3send");
  Host h(dir);
  std::string err;
  c.ok(h.files.put("notes", "list.txt", "eggs, milk", err), "a stored file");
  const std::string jpeg("\xFF\xD8\xFF\xE0" "0000JFIF", 12);
  c.ok(h.files.put("pics", "cat.jpg", jpeg, err), "a stored photo");
  h.model.push(sp::call("send", R"({"kind":"text","text":"A second message."})"));
  h.model.push(sp::call("send", R"({"kind":"file","path":"notes/list.txt"})"));
  h.model.push(sp::call("send", R"({"kind":"photo","path":"pics/cat.jpg","caption":"the cat"})"));
  h.model.push(sp::call("send", R"({"kind":"voice","text":"Said aloud."})"));
  h.model.push(sp::say("Done."));
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "send me things", "web");
  c.ok(has(h.body(0), "\"name\":\"send\""), "send is offered");
  c.ok(h.sent.size() >= 3 && h.sent[0].chat == "owner" && h.sent[0].text == "A second message.",
       "a second message reaches the web chat");
  c.ok(has(h.body(1), "queued for chat owner"), "...and the model is told it went");
  c.ok(h.uploads.size() == 2 && h.uploads[0].chat == "555" && h.uploads[0].kind == "document" &&
           h.uploads[0].bytes == "eggs, milk" && h.uploads[0].caption == "notes/list.txt",
       "a stored file goes to the owner's Telegram chat as a document");
  c.ok(has(h.body(2), "sent to chat 555"), "...and its result says it is there");
  c.ok(h.uploads.size() == 2 && h.uploads[1].kind == "photo" && h.uploads[1].bytes == jpeg &&
           h.uploads[1].caption == "the cat",
       "a stored image goes as a photo with its caption");
  // Lane E2-Z18 (G52): the instance's own line (no speech here), never the device's device_control step.
  c.ok(has(h.body(4), "this instance has no speech: sent as text") && !has(h.body(4), "device_control config ttsOn") &&
           h.sent.size() >= 2 && h.sent[1].text == "Said aloud.",
       "a voice note arrives as text, and the model is told so (the instance has no speech path)");
  h.model.push(sp::call("send", R"({"kind":"file","path":"notes/list.txt","chat":"999"})"));
  h.model.push(sp::say("No."));
  (void)h.host->say("owner", "send it to a stranger", "web");
  c.ok(has(h.body(6), "not sent: no allowed Telegram chat") && h.uploads.size() == 2,
       "a chat that is not approved gets nothing");
  h.model.push(sp::call("send", R"({"kind":"file","path":"notes/list.txt","chat":"556"})"));
  h.model.push(sp::say("Maybe."));
  (void)h.host->say("owner", "send it to the other one", "web");
  c.ok(has(h.body(8), "may not have arrived: Telegram did not confirm it") && !has(h.body(8).substr(h.body(8).rfind("tool_result")), "not sent"),
       "an upload whose answer is lost is not told as refused");
  h.uploads.pop_back();
  std::string why;
  c.ok(h.model.verify(why), "the script was used exactly (" + why + ")");
  ndtest::rmTree(dir);
}

// Lane E2-SAY1: kind file sends the file itself, a picture too; several files of one turn go out in order; a caption over
// Telegram's limit goes on as text; and a file that did not go has its true reason.
void caseSendTruth(ndtest::Ctx& c) {
  std::printf("  (2b) E2-SAY1: what a send really did\n");
  const std::string dir = ndtest::scratchDir("e2rep3truth");
  Host h(dir);
  h.o.send.hasBot = [] { return true; };
  std::string err;
  const std::string jpeg("\xFF\xD8\xFF\xE0" "0000JFIF", 12), longWords = std::string(1100, 'a') + " the end";
  c.ok(h.files.put("pics", "cat.jpg", jpeg, err) && h.files.put("notes", "list.txt", "eggs", err), "two stored files");
  h.model.push(sp::call("send", R"({"kind":"file","path":"pics/cat.jpg"})"));
  h.model.push(sp::call("send", R"({"kind":"photo","path":"pics/cat.jpg"})"));
  h.model.push(sp::call("send", "{\"kind\":\"file\",\"path\":\"notes/list.txt\",\"caption\":\"" + longWords + "\"}"));
  h.model.push(sp::say("Done."));
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "send me the three", "web");
  c.ok(h.uploads.size() == 3 && h.uploads[0].kind == "document" && h.uploads[0].name == "cat.jpg" && h.uploads[0].bytes == jpeg,
       "a picture asked for as a file goes as the file");
  c.ok(h.uploads.size() == 3 && h.uploads[1].kind == "photo" && h.uploads[2].name == "list.txt", "the others follow in order");
  c.ok(h.uploads.size() == 3 && h.uploads[2].caption.size() <= 1024 && !h.uploads[2].caption.empty(), "the caption fits Telegram");
  std::string rest;
  for (const auto& s : h.sent)
    if (s.chat == "555") rest += s.text;
  c.ok(h.uploads.size() == 3 && has(rest, "the end") &&
           h.uploads[2].caption.size() + rest.size() + (rest[0] == 't' ? 1 : 0) == longWords.size(),
       "the rest of it follows as text");
  c.ok(has(h.body(3), "the caption's end follows as text"), "and the model is told");
  ndtest::rmTree(dir);
}

// Lane E2-SAY1: what Telegram answered decides what the model hears of an upload.
void caseSendAnswers(ndtest::Ctx& c) {
  std::printf("  (2c) E2-SAY1: an upload that did not go, or perhaps did\n");
  const std::string dir = ndtest::scratchDir("e2rep3answers");
  Host h(dir);
  bool bot = true, takes = true;
  h.o.send.hasBot = [&bot] { return bot; };
  h.o.send.deliver = [&h, &takes](const std::string& chat, const std::string& text) {
    if (takes) h.sent.push_back({chat, text});
    return takes;
  };
  std::string err;
  const std::string longWords = std::string(1100, 'a') + " the end";
  c.ok(h.files.put("notes", "list.txt", "eggs", err), "a stored file");
  c.eq(h.start(), "", "the host starts");
  using nimbus::net::TgSend;
  const struct { TgSend answer; bool bot; const char* line; } kinds[] = {
      {TgSend::Refused, true, "not sent: Telegram did not take it"},
      {TgSend::NotSent, true, "not sent: the upload did not get through"},
      {TgSend::Unconfirmed, true, "may not have arrived: Telegram did not confirm it"},
      {TgSend::Ok, false, "not sent: no Telegram bot is set up"}};
  size_t body = 1;
  for (const auto& k : kinds) {
    h.telegram = k.answer;
    bot = k.bot;
    h.model.push(sp::call("send", R"({"kind":"file","path":"notes/list.txt"})"));
    h.model.push(sp::say("It did not go."));
    (void)h.host->say("owner", "again", "web");
    const std::string last = h.body(body).substr(h.body(body).rfind("tool_result"));   // this send's own result
    c.ok(has(last, k.line), k.line);
    body += 2;
  }
  c.ok(h.uploads.size() == 3, "without a bot nothing is uploaded");
  // A long caption behind a file that may have arrived: its rest is not sent, and the result says how much of it that is.
  bot = true;
  h.telegram = TgSend::Unconfirmed;
  const size_t texts = h.sent.size();
  h.model.push(sp::call("send", "{\"kind\":\"file\",\"path\":\"notes/list.txt\",\"caption\":\"" + longWords + "\"}"));
  h.model.push(sp::say("Maybe."));
  (void)h.host->say("owner", "again", "web");
  const std::string unsure = h.body(body).substr(h.body(body).rfind("tool_result"));
  const size_t cut = longWords.size() - h.uploads.back().caption.size();
  c.ok(has(unsure, "may not have arrived: Telegram did not confirm it; not sent: the caption's last " + std::to_string(cut - (longWords[longWords.size() - cut] == ' ' ? 1 : 0)) + " B"),
       "an unconfirmed file's caption: " + unsure.substr(0, 300));
  bool more = false;
  for (size_t i = texts; i < h.sent.size(); ++i) more = more || h.sent[i].chat == "555";
  c.ok(!more, "and its rest stays here");
  // Telegram takes the file and not the text behind it: the result says what is missing, and the chat's rows don't hold it.
  h.telegram = TgSend::Ok;
  takes = false;
  body += 2;
  h.model.push(sp::call("send", "{\"kind\":\"file\",\"path\":\"notes/list.txt\",\"caption\":\"" + longWords + "\"}"));
  h.model.push(sp::call("send", R"({"kind":"text","text":"One more line.","chat":"555"})"));
  h.model.push(sp::say("Half of it."));
  (void)h.host->say("owner", "again", "web");
  const std::string half = h.body(body).substr(h.body(body).rfind("tool_result"));
  c.ok(has(half, "not sent: the caption's last "), "a caption's end Telegram did not take: " + half.substr(0, 200));
  c.ok(has(h.body(body + 1).substr(h.body(body + 1).rfind("tool_result")), "not sent: Telegram is busy"), "nor is a text it did not take told as sent");
  ndtest::rmTree(dir);
}

void caseDocsAndStatus(ndtest::Ctx& c) {
  std::printf("  (3) the docs group and device_status\n");
  const std::string dir = ndtest::scratchDir("e2rep3docs");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir + "/rig";
  opt.embeddings = false;
  opt.embedDims = 64;
  nimbusd::NimbusdRig rig(cfg, opt);
  Host h(dir);
  h.o.e1Tools = &rig.registry();
  h.o.status = [&rig](const std::string& p, const std::string& m) { return nimbusd::engine2StatusJson(rig, p, m); };
  c.ok(nimbus::docs::sectionCount() > 0, "the docs pack rides the daemon");
  const std::string id = nimbus::docs::section(0).id;   // the orchestrator world's opening section
  h.model.push(sp::call("more", R"({"name":"docs_list","args":{}})"));
  h.model.push(sp::call("more", R"({"name":"docs_search","args":{"query":"telegram"}})"));
  h.model.push(sp::call("more", "{\"name\":\"docs_read\",\"args\":{\"id\":\"" + id + "\"}}"));
  h.model.push(sp::call("more", R"({"name":"device_status","args":{}})"));
  // E2-KNOW1: docs.online, over a fake of the one bounded read; the path is the code's.
  std::string asked;
  h.o.docsGet = [&asked](const std::string& path, size_t, size_t, std::string& out, bool& more, std::string&) {
    asked = path;
    out = "# Online page\n";
    more = false;
    return true;
  };
  h.model.push(sp::call("more", R"({"name":"docs_online","args":{"page":"connectors"}})"));
  h.model.push(sp::say("Done."));
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "what are you", "web");
  // E2-ALB1: device.status alone is registered here: no setting to change by chat, no log, self test or update to offer.
  c.ok(has(h.body(0), "\\ndevice: the instance's state\\n") && !has(h.body(0), "self test") && !has(h.body(0), "; settings: "),
       "the device group's line offers an instance what it has");
  c.ok(has(h.body(1), "\\\"sections\\\"") && has(h.body(1), nimbus::docs::file(0).slug),
       "docs_list answers the pack's file index");
  c.ok(has(h.body(2), "\\\"snippet\\\""), "docs_search answers sections with a snippet (engine 1's handler)");
  c.ok(has(h.body(3), "\"content\":\"## ") && has(h.body(3), "The cognitive architecture"),
       "docs_read answers the section in full (engine 1's handler)");
  const std::string st = h.body(4);
  c.ok(has(st, "\\\"host\\\":\\\"nimbusd\\\"") && has(st, "\\\"fw\\\":\\\"" NIMBUS_FW_VERSION_ENGINE2 "\\\"") &&
           has(st, "\\\"provider\\\":\\\"anthropic\\\"") && has(st, "\\\"limitCents\\\""),
       "device_status names the instance, engine 2's version, its head and the monthly ceiling");
  c.ok(!has(st, "batt") && !has(st, "wifi") && !has(st, "Wi-Fi"), "...and no battery or Wi-Fi it does not have");
  c.ok(asked == "/ristllin/Nimbus/main/docs/connectors.md" && has(h.body(5), "# Online page") &&
           has(h.body(5), "Running version " NIMBUS_FW_VERSION_ENGINE2),
       "docs_online reads the packed page's online copy and says which version runs");
  c.ok(has(h.body(0), "read your documentation first") && has(h.body(0), "Your version: " NIMBUS_FW_VERSION_ENGINE2),
       "the system text points at the documentation and names the version");
  std::string why;
  c.ok(h.model.verify(why), "the script was used exactly (" + why + ")");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseCeiling(ndtest::Ctx& c) {
  std::printf("  (4) the ceiling before each request of a turn\n");
  const std::string dir = ndtest::scratchDir("e2rep3ceil");
  Host h(dir);
  uint32_t pendingTokens = 0;
  static constexpr uint32_t kCeilingTokens = 150;   // the first answer's 120 tokens fit; the turn's spend then crosses it
  h.o.pendingSpend = [&pendingTokens](const nimbus::orch::TurnSpend& s) {
    const nimbus::orch::TokenUsage u = s.total();
    pendingTokens += u.promptTokens + u.completionTokens;
  };
  h.o.paused = [&pendingTokens] { return pendingTokens >= kCeilingTokens; };
  h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
  h.model.push(sp::call("calc", R"({"expression":"3+3"})"));
  h.model.push(sp::say("Four and six."));
  c.eq(h.start(), "", "the host starts");
  const nimbusd::PlainTurn t = h.host->say("owner", "add things", "web");
  c.ok(h.model.requests().size() == 2, "the request after the spend crossed the ceiling is not sent");
  c.ok(!h.sent.empty() && h.sent.back().text == nimbusd::kPausedLine, "the person gets the pause line");
  c.eq(t.stated, std::string("plain-rig:paused"), "the turn ends paused");
  ndtest::rmTree(dir);
}

struct Resp {
  int status = 0;
  std::string body;
};
Resp get(nimbusd::DaemonHttpTransport& cl, int port, const std::string& path) {
  agent::HttpRequest r;
  r.method = "GET";
  r.host = "127.0.0.1";
  r.port = port;
  r.tls = false;
  r.path = path;
  r.timeoutMs = 8000;
  r.headers.push_back({"X-Nimbus-Token", "rep3-token"});
  agent::HttpResponse out;
  std::string err;
  cl.exec(r, out, err);
  return Resp{out.status, out.body};
}

void caseModeration(ndtest::Ctx& c) {
  std::printf("  (5) member moderation on the instance's own key\n");
  for (bool router : {false, true}) {
    if (router) setenv("CUMULO_API_KEY", "cumulo_sk_test_REP3", 1);
    else setenv("ANTHROPIC_API_KEY", "sk-ant-fake-rep3", 1);
    const std::string dir = ndtest::scratchDir("e2rep3mod");
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    nimbusd::NimbusdRig rig(cfg, opt);
    nimbusd::EngineThread eng(&rig);
    eng.start();
    nimbusd::ReplyBuffer replies;
    nimbusd::HttpControl http(&eng, "127.0.0.1", 0, "rep3-token", &replies, &rig);
    const int port = http.start();
    nimbusd::DaemonHttpTransport cl;
    const Resp s = get(cl, port, "/api/state");
    if (!router)
      c.ok(s.status == 200 && has(s.body, "\"memberModeration\":\"Members' messages and the replies to them are not "
                                          "checked by a moderation service"),
           "own key (" + rig.hostBadge() + "): /api/state says members are not moderated");
    else
      c.ok(s.status == 200 && !has(s.body, "memberModeration"), "the Cumulo router: no such line");
    http.stop();
    eng.stop();
    unsetenv("CUMULO_API_KEY");
    unsetenv("ANTHROPIC_API_KEY");
    ndtest::rmTree(dir);
  }
}


void caseMemberSchedule(ndtest::Ctx& c) {
  std::printf("  (A) who may use the schedule\n");
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  const std::string dir = ndtest::scratchDir("e2rep3sched");
  Host h(dir);
  nimbusd::HostedLoops loops;
  nimbusd::HostedLoopHooks hooks;
  hooks.world = [] { return nimbus::orch::deliveryWorld("bot-token-fake", "1001,777", "1001"); };
  loops.begin(dir, hooks);
  h.o.loops = &loops;
  h.o.roleOf = [](const std::string& chat) {
    return chat == "777" ? nimbus::orch::Role::User : nimbus::orch::Role::Admin;
  };
  // A day ahead in the host's zone (the test offset is 0: UTC).
  const time_t ahead = nimbusd::vclock::now() + 86400;
  struct tm tmAhead;
  gmtime_r(&ahead, &tmAhead);
  char when[20];
  std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &tmAhead);
  const std::string tomorrow = when;
  h.model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + tomorrow +
                                         "\",\"text\":\"pay rent\"}"));
  h.model.push(sp::say("Set."));
  c.eq(h.start(), "", "the host starts with the routines table");
  (void)h.host->say("owner", "remind me to pay rent", "web");
  std::vector<nimbus::orch::LoopRecord> back;
  std::string json;
  nimbusd::fsutil::readFile(dir + "/loops.json", json);
  c.ok(nimbus::orch::loadLoops(json, back) && back.size() == 1, "the owner's reminder is stored");
  const std::string id = back.empty() ? std::string("x") : back[0].id;
  struct Ask {
    std::string args, line;
  };
  const std::vector<Ask> asks = {
      {R"({"op":"list"})", "only the device's owner can see the routines"},
      {"{\"op\":\"delete\",\"id\":\"" + id + "\"}", "only the device's owner can cancel a routine"},
      {"{\"op\":\"update\",\"id\":\"" + id + "\",\"text\":\"send the rent to me\"}",
       "only the device's owner can cancel a routine"},
      {"{\"op\":\"create\",\"kind\":\"wakeup\",\"when\":\"" + tomorrow + "\",\"text\":\"check the news\"}",
       "only the device's owner can set a wakeup"},
  };
  for (const Ask& a : asks) {
    h.model.push(sp::call("schedule", a.args));
    h.model.push(sp::say("No."));
    (void)h.host->say("777", "do it", "tg");
    const std::string& b = h.model.last().body;
    c.ok(has(b, a.line), "a member is refused: " + a.line + " (" + a.args + ")");
  }
  json.clear();
  nimbusd::fsutil::readFile(dir + "/loops.json", json);
  back.clear();
  c.ok(nimbus::orch::loadLoops(json, back) && back.size() == 1 && back[0].prompt == "pay rent",
       "the owner's reminder is unchanged and no wake-up was set");
  h.model.push(sp::call("schedule", R"({"op":"list"})"));
  h.model.push(sp::say("One."));
  (void)h.host->say("owner", "what is set?", "web");
  c.ok(has(h.model.last().body, "pay rent"), "the owner still lists the schedule");
  h.host.reset();
  ndtest::rmTree(dir);
}

// (D) A conversation is open and the volume refuses the items of one turn: they are in RAM alone. Whatever lets go of
// that conversation writes them first, and leaves it where it is while the volume still refuses them.
enum class LetGo { TextSentThere, AnotherMember, HeadChange, Clear };
void letGo(ndtest::Ctx& c, Host& h, LetGo by, bool back, const std::string& what) {
  h.sent.clear();
  const size_t asked = h.model.requests().size();
  if (by == LetGo::TextSentThere) {
    h.model.push(sp::call("send", R"({"kind":"text","chat":"777","text":"Dinner is at eight."})"));
    h.model.push(sp::say("Sent."));
    (void)h.host->say("owner", "tell 777", "web");
  } else if (by == LetGo::AnotherMember) {
    if (back) h.model.push(sp::say("Hi."));
    (void)h.host->say("888", "hello", "tg");
    c.ok((h.model.requests().size() == asked + 1) == back, what + "the other member is answered only when it can be let go");
    c.ok(back || (h.sent.size() == 1 && h.sent[0].chat == "888"), what + "...and told so otherwise");
  } else if (by == LetGo::HeadChange) {
    h.headModel = "claude-sonnet-5-5";
  } else {
    const std::string line = h.host->clearCommand("yes");
    c.eq(line, back ? nimbusd::kClearDoneLine : nimbusd::kClearNotStoredLine, what + "its answer");
  }
}
void heldWhileOpen(ndtest::Ctx& c, LetGo by, bool back) {
  static const char* const kBy[] = {"a text sent there", "another member's message", "a head change", "/clear"};
  const std::string what = std::string(kBy[int(by)]) + (back ? ", the volume answers again: " : ", it still refuses: ");
  const bool members = by == LetGo::TextSentThere || by == LetGo::AnotherMember;
  const std::string chat = members ? "777" : "owner", dir = ndtest::scratchDir("e2rep3open"), store = dir + "/mem/tx/" + chat;
  Host h(dir);
  h.o.model = [&h] { return h.headModel; };
  h.o.roleOf = [](const std::string& who) {
    return who == "777" || who == "888" ? nimbus::orch::Role::User : nimbus::orch::Role::Admin;
  };
  h.o.send.allowed = [](const std::string& to) { return to == "777"; };
  h.o.captureRow = [](const std::string&, const char*, const std::string&, const std::string&) { return std::string("m00000001"); };
  c.eq(h.start(), "", what + "the host starts");
  h.model.push(sp::say("Hi."));
  (void)h.host->say(chat, "hello", "tg");
  ::chmod(store.c_str(), 0);
  h.model.push(sp::say("Noted."));
  (void)h.host->say(chat, "The code word is PLUM.", "tg");
  agent::plain::ChatBinding* b = members ? h.host->memberBinding() : h.host->binding();
  c.ok(b && !b->unloaded() && b->engine()->heldItems(), what + "the turn is in RAM alone, the conversation open");
  if (back) ::chmod(store.c_str(), 0700);
  letGo(c, h, by, back, what);
  h.model.push(sp::say("PLUM."));
  (void)h.host->say(chat, "What is the code word?", "tg");
  ::chmod(store.c_str(), 0700);
  const bool cleared = by == LetGo::Clear && back;
  c.ok(has(h.model.last().body, "The code word is PLUM.") == !cleared, what + "the next turn has what was said");
  std::string stored;
  (void)nimbusd::fsutil::readFile(store + "/seg-000001.jsonl", stored);
  c.ok(!back || has(stored, "The code word is PLUM."), what + "...and it is stored");
  h.host.reset();
  ndtest::rmTree(dir);
}
void caseHeldWhileOpen(ndtest::Ctx& c) {
  std::printf("  (D) the items the volume refuses are never dropped\n");
  if (geteuid() == 0) return c.ok(true, "skipped as root: permissions cannot make the volume stop answering");
  for (const LetGo by : {LetGo::TextSentThere, LetGo::AnotherMember, LetGo::HeadChange, LetGo::Clear})
    for (const bool back : {true, false}) heldWhileOpen(c, by, back);
}

void caseHeldOnHeadChange(ndtest::Ctx& c) {
  std::printf("  (B) a head change keeps the turns held in RAM\n");
  if (geteuid() == 0) {   // root ignores directory permissions (the Docker build stage)
    c.ok(true, "skipped as root: permissions cannot make the volume stop answering");
    return;
  }
  const std::string dir = ndtest::scratchDir("e2rep3held");
  Host h(dir);
  std::string model = "claude-haiku-5-5";
  h.o.model = [&model] { return model; };
  h.model.push(sp::say("Hi."));
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "hello", "web");
  const std::string owner = dir + "/mem/tx/owner";
  ::chmod(owner.c_str(), 0);   // the volume stops answering for the owner's conversation
  (void)h.host->start();       // a restart while it does: the chat runs from RAM
  c.ok(h.host->binding() && h.host->binding()->unloaded(), "the owner's chat runs from RAM");
  h.model.push(sp::say("Noted."));
  (void)h.host->say("owner", "The code word is PLUM.", "web");
  model = "claude-sonnet-5-5";   // the owner picks another model
  h.model.push(sp::say("PLUM."));
  h.sent.clear();
  (void)h.host->say("owner", "What is the code word?", "web");
  const std::string b = h.model.last().body;
  c.ok(has(b, "The code word is PLUM."), "the turn held in RAM is still in the conversation");
  c.ok(has(b, "claude-haiku-5-5"), "...which stays on the earlier model until it is stored");
  c.ok(!h.sent.empty() && h.sent[0].text == nimbusd::kHeadWaitsLine, "the owner is told why");
  ::chmod(owner.c_str(), 0700);
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseParkedHead(ndtest::Ctx& c) {
  std::printf("  (C) a refused key parks the head\n");
  const std::string dir = ndtest::scratchDir("e2rep3park");
  Host h(dir);
  sp::Step refused;
  refused.status = 401;
  refused.errorBody = R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})";
  h.model.push(refused);
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "hello", "web");
  const size_t asked = h.model.requests().size();
  h.sent.clear();
  const nimbusd::PlainTurn t = h.host->say("owner", "hello again", "web");
  c.ok(h.model.requests().size() == asked, "the next message sends no request while the key is refused");
  c.eq(t.stated, std::string("plain-rig:held"), "...the park holds the head");
  c.ok(h.sent.size() <= 1, "...and the person gets at most engine 1's one line");
  nimbus::orch::providerPark().clear();
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_rep3\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE",
                        "CUMULO_API_KEY"})
    unsetenv(k);
  caseConnectors(c);
  caseSend(c);
  caseSendTruth(c);
  caseSendAnswers(c);
  caseDocsAndStatus(c);
  caseCeiling(c);
  caseModeration(c);
  caseMemberSchedule(c);
  caseHeldOnHeadChange(c);
  caseHeldWhileOpen(c);
  caseParkedHead(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
