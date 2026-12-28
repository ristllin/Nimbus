// test_cumulo_only_media - lane E2-CUM1 (tests-page-8), offline: every medium of an instance whose only key is a Cumulo key, times
// every service behind Cumulo, on the options the daemon itself fills (engine2_options.h) and the real rig. No key is real.
//
// A row of the table says what is asked over Cumulo (path and model), what the limits hear of it (what for, whose, which model, in
// millionths of a dollar), and what is read of it; where that service does not do it, the refusal, and nothing is asked. Each
// request must go to Cumulo, with the Cumulo key alone, and say when Cumulo is to end it. A medium without its row fails, and so
// does a kind of paid call that no medium here makes and that is not named with its reason (elsewhere()).
//
// Red before: only tests with an own key, or with a key function of their own, saw these paths. A photo was never read in words
// (ruling 709), and a helper on Claude, Mistral or Z.ai was booked at OpenAI's dearest price.
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_options.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/provider_slots.h"
#include "test_util.h"

namespace sp = harness_test::scripted;
namespace o = nimbus::orch;
namespace tr = agent::plain::texts::tool_results;

namespace {

const char kKey[] = "cumulo_sk_test_media";
const char kOwner[] = "555";
bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
bool ends(const std::string& s, const std::string& tail) {
  return s.size() >= tail.size() && !s.compare(s.size() - tail.size(), tail.size(), tail);
}
std::string base64(const std::string& raw) {
  std::string out;
  for (size_t i = 0; i < agent::base64Len(raw.size()); ++i)
    out += agent::detail::b64At(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), i);
  return out;
}

// ---- the services behind Cumulo ---------------------------------------------------------------------------------------------

struct Upstream {
  const char *id, *head, *chat;     // the model the owner picks for his chats, and where its requests go
  uint64_t round;                   // one scripted answer of it (100 tokens in, 20 out), by its price row
  const char* helper;               // the model helpers and summaries run on
  const char* search;               // the path of a search there
  bool shipped = false;             // the models are the shipped ones: nothing is picked
};
const Upstream kUpstreams[] = {
    {"openai", "openai/gpt-5.6", "openai/v1/responses", 1100, "openai/gpt-5.6-luna", "/v1/responses", true},
    {"anthropic", "anthropic/claude-sonnet-5-6", "anthropic/v1/messages", 400, "anthropic/claude-haiku-5-5", "/v1/messages"},
    {"mistral", "mistral/mistral-large-4-0", "mistral/v1/chat/completions", 112, "mistral/mistral-large-4-0", "/v1/conversations"},
    {"zai", "zai/glm-5.3", "zai/chat/completions", 228, "zai/glm-5.3-flash", "/chat/completions"},
};

// Cumulo's list of abilities where this service alone does each of them. A way that this version cannot speak is no offer.
std::string abilitiesOf(const Upstream& up) {
  const std::string by = std::string("\"upstream\":\"") + up.id + "\",\"path\":\"", own = up.id;
  const auto row = [&by](const char* id, const std::string& path, const char* more) {
    return std::string("{\"id\":\"") + id + "\",\"open\":true,\"via\":[{" + by + path + "\"," + more + "}]}";
  };
  return "{\"v\":1,\"charged\":true,\"abilities\":[" +
         row("web_search", up.search, own == "openai" ? R"("model":"gpt-6-luna","micro_usd":10000,"credits":2,"credits_max":5,"cap":2)"
                                                      : R"("model":"claude-haiku-5-5","micro_usd":10000,"credits":2,"credits_max":5,"cap":3)") + "," +
         row("image", "/v1/images/generations", R"("model":"gpt-image-2.5-flare","quality":"medium","micro_usd":13200,"credits":2,"credits_max":8)") + "," +
         row("voice_in", "/v1/audio/transcriptions", own == "openai" ? R"("model":"gpt-4o-mini-transcribe","micro_usd":3000,"credits":1,"credits_max":1)"
                                                                     : R"("model":"voxtral-mini-2602","micro_usd":3500,"credits":1,"credits_max":1)") + "," +
         row("voice_out", "/v1/audio/speech", own == "openai" ? R"("model":"gpt-4o-mini-tts","voice":"alloy","micro_usd":15000,"credits":1,"credits_max":4)"
                                                              : R"("model":"voxtral-mini-tts-2603","voice":"en_paul_happy","micro_usd":13000,"credits":1,"credits_max":4)") + "]}";
}

const std::string kJpeg = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'j');
const std::string kJpeg2 = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'k');
const std::string kMade = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'm');
const std::string kPdf = "%PDF-1.7\n" + std::string(900, 'd');
const std::string kNotes = "Water the figs on Sunday.\n";
const std::string kClip = [] {   // 60 whole MP3 frames
  std::string s;
  for (int i = 0; i < 60; ++i) s += std::string("\xFF\xFB\x90\x00", 4) + std::string(413, '\x11');
  return s;
}();
const char kFoundByOpenAi[] = R"({"id":"resp_1","status":"completed","model":"gpt-6-luna","output":[{"type":"web_search_call","id":"ws_1",
"status":"completed","action":{"type":"search","query":"bridge"}},{"type":"message","id":"msg_1","status":"completed","role":"assistant",
"content":[{"type":"output_text","text":"The bridge opened on 3 May 2026.","annotations":[]}]}],
"usage":{"input_tokens":5000,"output_tokens":100,"total_tokens":5100}})";
const char kFoundByClaude[] = R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[{"type":"server_tool_use",
"id":"srvtoolu_1","name":"web_search","input":{"query":"bridge"}},{"type":"web_search_tool_result","tool_use_id":"srvtoolu_1","content":[
{"type":"web_search_result","url":"https://news.example/a","title":"Bridge opens","encrypted_content":"RW5j"}]},{"type":"text",
"text":"The bridge opened on 3 May 2026."}],"stop_reason":"end_turn","usage":{"input_tokens":5000,"output_tokens":100,
"server_tool_use":{"web_search_requests":1}}})";

// Everything the instance can reach. The chat's own answers are scripted, the rest is answered by path.
struct World {
  struct Asked {
    std::string host, path, model, keys, body;
    uint32_t deadlineMs = 0, timeoutMs = 0;
    bool chat = false;   // a round of the running conversation
  };
  std::vector<Asked> all;
  std::string abilities;
  sp::ScriptedProvider head;
  bool inTurn = false;

  struct Door : agent::HttpTransport {
    World& w;
    const bool ofChat;
    Door(World& at, bool chat) : w(at), ofChat(chat) {}
    bool exec(const agent::HttpRequest& q, agent::HttpResponse& out, std::string& err) override {
      w.note(q, ofChat && w.inTurn);
      if (ofChat) return w.head.exec(q, out, err);
      out = agent::HttpResponse();
      out.status = 200;
      out.body = w.answer(w.all.back());
      return true;
    }
  } rig{*this, false}, chat{*this, true};

  void note(const agent::HttpRequest& q, bool ofTurn) {
    Asked a;
    a.host = q.host;
    a.path = q.path;
    a.body = agent::materializeBody(q);
    a.timeoutMs = q.timeoutMs;
    a.chat = ofTurn;
    for (const auto& h : q.headers) {
      std::string name = h.first;
      for (char& ch : name) ch = char(std::tolower((unsigned char)ch));
      if (name == "authorization" || name == "x-api-key" || name == "api-key") a.keys += name + ": " + h.second + ";";
      if (name == agent::providers::kRoutedDeadlineHeader) a.deadlineMs = uint32_t(std::strtoul(h.second.c_str(), nullptr, 10));
    }
    JsonDocument d;
    if (deserializeJson(d, a.body) == DeserializationError::Ok) a.model = d["model"] | "";
    const std::string field = "name=\"model\"\r\n\r\n";   // a form
    const size_t at = a.body.find(field);
    if (a.model.empty() && at != std::string::npos) a.model = a.body.substr(at + field.size(), a.body.find('\r', at + field.size()) - at - field.size());
    all.push_back(std::move(a));
  }
  std::string answer(const Asked& a) const {
    if (ends(a.path, "/router/models")) return R"({"object":"list","data":[]})";
    if (ends(a.path, "/router/abilities")) return abilities;
    if (ends(a.path, "/images/generations"))
      return "{\"created\":1,\"data\":[{\"b64_json\":\"" + base64(kMade) + "\"}],\"usage\":{\"input_tokens\":20,\"output_tokens\":439}}";
    if (ends(a.path, "/audio/transcriptions")) return "{\"text\":\"Water the figs?\"}";
    if (ends(a.path, "/audio/speech")) return has(a.path, "/mistral/") ? "{\"audio_data\":\"" + base64(kClip) + "\"}" : kClip;
    if (ends(a.path, "/embeddings")) return vectorOf(a);
    if (has(a.body, "\"web_search")) return ends(a.path, "/messages") ? kFoundByClaude : kFoundByOpenAi;
    const bool helper = has(a.body, "BEGIN-TASK");
    const std::string said = helper ? "Done." : "A red cat.", in = helper ? "20000" : "900", out = helper ? "2000" : "50";
    if (ends(a.path, "/messages"))
      return "{\"content\":[{\"type\":\"text\",\"text\":\"" + said + "\"}],\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":" + in +
             ",\"output_tokens\":" + out + "}}";
    return "{\"choices\":[{\"message\":{\"content\":\"" + said + "\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":" + in +
           ",\"completion_tokens\":" + out + "}}";
  }
  static std::string vectorOf(const Asked& a) {
    std::string v;
    for (int i = 0; i < (has(a.path, "/openai/") ? 1536 : 1024); ++i) v += i ? ",0.25" : "0.5";
    return "{\"data\":[{\"embedding\":[" + v + "]}],\"usage\":{\"prompt_tokens\":1000}}";
  }
};

// ---- the instance -----------------------------------------------------------------------------------------------------------

// What the limits heard: "<what for> <whose key> <model> <millionths of a dollar>", in order ("credits" for a sum that the wallet pays
// beyond the tokens, or without any); and which seams were heard at all.
std::vector<std::string>& booked() {
  static std::vector<std::string> v;
  return v;
}
std::map<std::string, bool>& seams() {
  static std::map<std::string, bool> m;
  return m;
}
nimbusd::NimbusdRig*& pricing() {
  static nimbusd::NimbusdRig* r = nullptr;
  return r;
}
void book(const std::string& what, const std::string& provider, const o::TurnSpend& t, uint64_t more) {
  booked().push_back(what + " " + provider + " " + (t.n ? t.slot[0].model : "credits") + " " + std::to_string(o::addSatMicro(pricing()->spendCeiling().price(t), more)));
}

struct Inst {
  const Upstream& up;
  std::string dir = ndtest::scratchDir("cumonly");
  World world;
  nimbusd::Config cfg;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::Engine2Route route;
  std::string why;
  std::vector<std::string> said;       // to a chat
  std::vector<std::string> uploads;    // the bytes of each file sent to Telegram
  uint64_t chatMicro = 0;              // the rounds of the conversation, as booked
  size_t before = 0;                   // the requests of the start

  explicit Inst(const Upstream& u) : up(u) {
    ndtest::rmTree(dir);
    for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "Z_AI_TOKEN", "TELEGRAM_BOT_TOKEN",
                          "NIMBUSD_PRIORITY", "NIMBUSD_SUB_PRIORITY", "NIMBUSD_ORCH_HOST", "NIMBUSD_EMBED_HOST"})
      unsetenv(k);
    setenv("CUMULO_API_KEY", kKey, 1);
    setenv("NIMBUSD_DATA_DIR", dir.c_str(), 1);
    setenv("NIMBUSD_ENGINE", "2", 1);   // as the image sets it
    setenv("NIMBUSD_TG_CHAT_ID", kOwner, 1);
    o::providerPark().clear();
    world.abilities = abilitiesOf(up);
    if (std::string(up.id) == "zai") world.head.chatShape = sp::ChatShape::Zai;
    if (std::string(up.id) == "mistral") world.head.chatShape = sp::ChatShape::Mistral;
    rig.reset(new nimbusd::NimbusdRig(cfg, nimbusd::rigOptionsFor(cfg), &world.rig));
    pricing() = rig.get();
    o::installSeamMeter(+[](o::SpendSeam seam, const char* provider, const o::TurnSpend& t, uint64_t more) {
      seams()[o::spendSeamSlug(seam)] = true;
      book(o::spendSeamSlug(seam), provider, t, more);
    });
    if (!up.shipped) {
      rig->setRouterPick(up.head);
      (void)rig->applySubModel("cumulo", up.helper);
    }
    (void)rig->verifyProvider("cumulo");   // as the daemon does at its start
    start();
    for (int k = 0; k < 3; ++k) nimbusd::vclock::advance(30), rig->spendTick();   // what costs something is said first
    before = world.all.size();
    booked().clear();
    said.clear();
  }
  ~Inst() {
    host.reset();
    o::installSeamMeter(nullptr);
    pricing() = nullptr;
    ndtest::rmTree(dir);
  }
  void start() {
    const auto deliver = [this](const std::string&, const std::string& t) { said.push_back(t); };
    rig->setDeliver(deliver);
    rig->setTelegramOut([this](const std::string&, const std::string& t) { return said.push_back(t), true; });
    nimbusd::Engine2Options e = nimbusd::engine2OptionsFor(cfg, *rig);
    e.deliver = deliver;
    e.transport = &world.chat;
    e.spend = [this](const o::TurnSpend& t, const std::string& tag) {
      seams()[o::spendSeamSlug(tag == "compact" ? o::SpendSeam::Fold : o::SpendSeam::Head)] = true;
      if (tag == "compact") return book(tag, t.n ? t.slot[0].host : "", t, 0);
      for (size_t i = 0; i < t.n; ++i)
        if (std::string(t.slot[i].host) + "/" + t.slot[i].model != std::string("cumulo/") + up.head) said.push_back(std::string("booked: ") + t.slot[i].model);
      chatMicro += rig->spendCeiling().price(t);
    };
    e.send.media = [this](const std::string&, const std::string&, const std::string&, const std::string& bytes, const std::string&) {
      return uploads.push_back(bytes), nimbus::net::TgSend::Ok;
    };
    host.reset(new nimbusd::Engine2Host(e));
    why = host->start();
    route = nimbusd::engine2Route(*rig, *host, deliver);
  }

  // One message of the owner; the model's answers in it are `steps`.
  void say(const std::string& text, const std::vector<nimbusd::PhotoIn>& with, std::vector<sp::Step> steps) {
    for (sp::Step& s : steps) {
      s.model = std::string(up.head).substr(std::string(up.head).find('/') + 1);
      world.head.push(s);
    }
    world.inTurn = true;
    route.say(kOwner, text, with);
    world.inTurn = false;
  }
  // One message in which the model calls a tool. What it reads of it is in the next request.
  std::string tool(const char* name, const std::string& args) {
    say("Please.", {}, {sp::call(name, args), sp::say("Fine.")});
    return lastChat();
  }
  std::string lastChat() const {
    for (size_t i = world.all.size(); i-- > 0;)
      if (world.all[i].chat) return world.all[i].body;
    return std::string();
  }
  std::string heardLast() const { return said.empty() ? std::string() : said.back(); }
};

nimbusd::PhotoIn photo(const std::string& bytes) {
  nimbusd::PhotoIn p;
  p.bytes = std::make_shared<const std::string>(bytes);
  return p;
}

// ---- the media --------------------------------------------------------------------------------------------------------------

const char kSeen[] = "(the photo itself)";
// The photos themselves in the request, or what stands there for them.
std::string photosIn(const std::string& body, const std::vector<std::string>& photos) {
  size_t there = 0;
  for (const std::string& p : photos) there += has(body, base64(p));
  return there == photos.size() ? kSeen : there ? "(some of the photos)" : body;
}

std::string onePhoto(Inst& i) {
  i.say("What is this?", {photo(kJpeg)}, {sp::say("A cat.")});
  return photosIn(i.lastChat(), {kJpeg});
}
std::string album(Inst& i) {
  i.say("Which one?", {photo(kJpeg), photo(kJpeg2)}, {sp::say("The first.")});
  return photosIn(i.lastChat(), {kJpeg, kJpeg2});
}
std::string photoAgain(Inst& i) {
  i.say("Keep this.", {photo(kJpeg)}, {sp::say("Kept.")});
  const std::string first = i.lastChat();
  const std::string ref = first.substr(first.find("ref=") + 4, 16);
  const std::string body = i.tool("view", "{\"id\":\"p" + ref + "\"}");
  return photosIn(body, {kJpeg});
}
std::string voiceNote(Inst& i) {
  nimbusd::PhotoIn p;
  p.bytes = nimbusd::photoBudget().hold(std::string("OggS\0\x02", 6) + std::string(3000, 'v'));
  p.note = std::make_shared<const nimbusd::VoiceNote>();
  const bool can = i.rig->abilityState(o::Ability::VoiceIn) == o::AbilityState::Ok;
  i.say("", {p}, can ? std::vector<sp::Step>{sp::say("Yes.")} : std::vector<sp::Step>{});
  return can ? i.lastChat() : i.heardLast();
}
std::string spokenReply(Inst& i) {
  (void)i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.ttsOn = true; });
  for (int k = 0; k < 3; ++k) nimbusd::vclock::advance(30), i.rig->spendTick();
  const std::string read = i.tool("send", R"({"kind":"voice","text":"The figs want water today, about two liters each."})");
  return i.uploads == std::vector<std::string>{kClip} ? "(the sound) " + read : read;
}
std::string picture(Inst& i) { return i.tool("more", R"({"name":"image_generate","args":{"prompt":"A red cat","describe":true}})"); }
std::string webSearch(Inst& i) { return i.tool("web_search", R"({"query":"when did the bridge open"})"); }
std::string pageFetch(Inst& i) { return i.tool("more", R"({"name":"fetch_url","args":{"url":"https://news.example/a","path":"docs/a.html"}})"); }

// A helper with one file. As shipped nobody names who runs it.
std::string helperWith(Inst& i, const char* name, const std::string& bytes, const std::string& asSent) {
  std::string err;
  (void)i.rig->files().put("house", name, bytes, err);
  const std::string who = i.up.shipped ? std::string() : std::string(",\"provider\":\"cumulo\",\"model\":\"") + i.up.helper + "\"";
  const std::string read = i.tool("agent_start", std::string(R"({"name":"look","task":"BEGIN-TASK read it","files":["house/)") + name + "\"]" + who + "}");
  for (const World::Asked& a : i.world.all)
    if (!a.chat && has(a.body, "BEGIN-TASK") && has(a.body, asSent)) return "(the file itself) " + read;
  return read;
}
std::string helperPhoto(Inst& i) { return helperWith(i, "front.jpg", kJpeg, base64(kJpeg)); }
std::string helperPdf(Inst& i) { return helperWith(i, "deed.pdf", kPdf, base64(kPdf)); }
std::string helperText(Inst& i) { return helperWith(i, "notes.md", kNotes, "Water the figs on Sunday."); }

// The owner picks who turns his memories into vectors; then one is kept, and found again by the model's search.
std::string memory(Inst& i) {
  int status = 0;
  const std::string by = i.up.id, model = by == "openai" ? "text-embedding-3-small" : "mistral-embed";
  if (by != "mistral") {   // the shipped one
    const std::string refused = i.rig->applyEmbedCfg(by, model, by == "openai" ? 1536 : 1024, true, status);
    if (!refused.empty()) return refused;
  }
  (void)i.rig->callTool("memory.write", R"({"content":"Priya is vegetarian"})");
  return i.tool("search", R"({"query":"what does Priya eat","scope":"memories"})");
}

std::string summary(Inst& i) {
  for (int k = 0; k < 9; ++k) i.say("Message " + std::to_string(k) + " about the garden.", {}, {sp::say("Reply " + std::to_string(k) + ".")});
  sp::Step s = sp::say("+F The person talks about the garden.");
  s.usage.input = 5000;
  s.model = std::string(i.up.helper).substr(std::string(i.up.helper).find('/') + 1);   // as the service answers
  i.world.head.push(s);
  (void)i.host->requestCompaction();
  for (int k = 0; k < 4 && booked().empty(); ++k) (void)i.host->idle(false);
  return booked().empty() ? "no summary" : "a summary";
}

struct Medium {
  const char* id;
  std::string (*run)(Inst&);   // what is read of it
  o::Ability ability;          // Chat where it is none of the others
};
const Medium kMedia[] = {
    {"photo", onePhoto, o::Ability::Photos},
    {"album", album, o::Ability::Photos},
    {"photo again", photoAgain, o::Ability::Photos},
    {"voice note", voiceNote, o::Ability::VoiceIn},
    {"spoken reply", spokenReply, o::Ability::VoiceOut},
    {"picture", picture, o::Ability::ImageMake},
    {"web search", webSearch, o::Ability::Search},
    {"helper with a photo", helperPhoto, o::Ability::Chat},
    {"helper with a PDF", helperPdf, o::Ability::Chat},
    {"helper with a text", helperText, o::Ability::Chat},
    {"page fetch", pageFetch, o::Ability::Chat},
    {"memory", memory, o::Ability::Memory},
    {"summary", summary, o::Ability::Chat},
};

// ---- the table --------------------------------------------------------------------------------------------------------------

struct Cell {
  int rounds;           // requests of the conversation itself, each at the picked model's price
  std::string asked;    // the others, "<path after /router/> <model>;" in order
  std::string heard;    // what the limits heard of those, in order
  std::string read;     // words that the model or the owner reads
};
using Row = std::map<std::string, Cell>;   // upstream -> cell

const char kNoPictures[] = "Cumulo doesn't offer pictures for this key yet", kNoSearch[] = "Cumulo doesn't offer web search for this key yet";
const char kNoFetch[] = "no tool fetch_url behind more";   // an instance has no such tool, whatever its keys

const std::map<std::string, Row>& cells() {
  static const std::map<std::string, Row> t = {
      {"photo", {{"openai", {1, "", "", kSeen}},
                 {"anthropic", {1, "", "", kSeen}},
                 {"mistral", {1, "", "", kSeen}},
                 {"zai", {1, "openai/v1/chat/completions gpt-5.6-luna;", "vision-fallback cumulo openai/gpt-5.6-luna 240;", "A red cat."}}}},
      {"album", {{"openai", {1, "", "", kSeen}},
                 {"anthropic", {1, "", "", kSeen}},
                 {"mistral", {1, "", "", kSeen}},
                 {"zai", {1, "openai/v1/chat/completions gpt-5.6-luna;openai/v1/chat/completions gpt-5.6-luna;",
                          "vision-fallback cumulo openai/gpt-5.6-luna 240;vision-fallback cumulo openai/gpt-5.6-luna 240;", "A red cat."}}}},
      {"photo again", {{"openai", {3, "", "", kSeen}},
                       {"anthropic", {3, "", "", kSeen}},
                       {"mistral", {3, "", "", kSeen}},
                       {"zai", {3, "openai/v1/chat/completions gpt-5.6-luna;", "vision-fallback cumulo openai/gpt-5.6-luna 240;", "A red cat."}}}},
      {"voice note", {{"openai", {1, "openai/v1/audio/transcriptions gpt-4o-mini-transcribe;", "stt cumulo credits 10000;", "Water the figs?"}},
                      {"mistral", {1, "mistral/v1/audio/transcriptions voxtral-mini-2602;", "stt cumulo credits 10000;", "Water the figs?"}},
                      {"anthropic", {0, "", "", nimbusd::kVoiceNobody}},
                      {"zai", {0, "", "", nimbusd::kVoiceNobody}}}},
      {"spoken reply", {{"openai", {2, "openai/v1/audio/speech gpt-4o-mini-tts;", "tts cumulo credits 10000;", "(the sound)"}},
                        {"mistral", {2, "mistral/v1/audio/speech voxtral-mini-tts-2603;", "tts cumulo credits 10000;", "(the sound)"}},
                        {"anthropic", {2, "", "", tr::kSendVoiceNobody}},
                        {"zai", {2, "", "", tr::kSendVoiceNobody}}}},
      {"picture", {{"openai", {2, "openai/v1/images/generations gpt-image-2.5-flare;openai/v1/chat/completions gpt-5.6-luna;",
                               "image-gen cumulo openai/gpt-image-2.5-flare 20000;vision-fallback cumulo openai/gpt-5.6-luna 240;", "A red cat."}},
                   {"anthropic", {2, "", "", kNoPictures}},
                   {"mistral", {2, "", "", kNoPictures}},
                   {"zai", {2, "", "", kNoPictures}}}},
      {"web search", {{"openai", {2, "openai/v1/responses gpt-6-luna;", "sub cumulo openai/gpt-6-luna 550;sub cumulo credits 19450;", "The bridge opened on 3 May 2026."}},
                      {"anthropic", {2, "anthropic/v1/messages claude-haiku-5-5;", "sub cumulo anthropic/claude-haiku-5-5 550;sub cumulo credits 19450;", "The bridge opened on 3 May 2026."}},
                      {"mistral", {2, "", "", kNoSearch}},
                      {"zai", {2, "", "", kNoSearch}}}},
      {"helper with a photo", {{"openai", {2, "openai/v1/chat/completions gpt-5.6-luna;", "sub cumulo openai/gpt-5.6-luna 6400;", "(the file itself)"}},
                               {"anthropic", {2, "anthropic/v1/messages claude-haiku-5-5;", "sub cumulo anthropic/claude-haiku-5-5 3000;", "(the file itself)"}},
                               {"mistral", {2, "mistral/v1/chat/completions mistral-large-4-0;", "sub cumulo mistral/mistral-large-4-0 18200;", "(the file itself)"}},
                               {"zai", {2, "zai/chat/completions glm-5.3-flash;", "sub cumulo zai/glm-5.3-flash 4000;", "(the file itself)"}}}},
      {"helper with a PDF", {{"openai", {2, "openai/v1/chat/completions gpt-5.6-luna;", "sub cumulo openai/gpt-5.6-luna 6400;", "(the file itself)"}},
                             {"anthropic", {2, "anthropic/v1/messages claude-haiku-5-5;", "sub cumulo anthropic/claude-haiku-5-5 3000;", "(the file itself)"}},
                             {"mistral", {2, "", "", "; it can go to cumulo/openai/gpt-5.6-luna"}},
                             {"zai", {2, "zai/chat/completions glm-5.3-flash;", "sub cumulo zai/glm-5.3-flash 4000;", "(the file itself)"}}}},
      {"helper with a text", {{"openai", {2, "openai/v1/chat/completions gpt-5.6-luna;", "sub cumulo openai/gpt-5.6-luna 6400;", "(the file itself)"}},
                              {"anthropic", {2, "anthropic/v1/messages claude-haiku-5-5;", "sub cumulo anthropic/claude-haiku-5-5 3000;", "(the file itself)"}},
                              {"mistral", {2, "mistral/v1/chat/completions mistral-large-4-0;", "sub cumulo mistral/mistral-large-4-0 18200;", "(the file itself)"}},
                              {"zai", {2, "zai/chat/completions glm-5.3-flash;", "sub cumulo zai/glm-5.3-flash 4000;", "(the file itself)"}}}},
      {"page fetch", {{"openai", {2, "", "", kNoFetch}}, {"anthropic", {2, "", "", kNoFetch}}, {"mistral", {2, "", "", kNoFetch}}, {"zai", {2, "", "", kNoFetch}}}},
      {"memory", {{"openai", {2, "openai/v1/embeddings text-embedding-3-small;openai/v1/embeddings text-embedding-3-small;",
                              "embed cumulo openai/text-embedding-3-small 20;embed cumulo openai/text-embedding-3-small 20;", "Priya is vegetarian"}},
                  {"mistral", {2, "mistral/v1/embeddings mistral-embed;mistral/v1/embeddings mistral-embed;",
                               "embed cumulo mistral/mistral-embed 100;embed cumulo mistral/mistral-embed 100;", "Priya is vegetarian"}},
                  {"anthropic", {0, "", "", "Choose Cumulo Nimbus, OpenAI or Mistral."}},
                  {"zai", {0, "", "", "Choose Cumulo Nimbus, OpenAI or Mistral."}}}},
      {"summary", {{"openai", {9, "openai/v1/responses gpt-5.6-luna;", "compact cumulo openai/gpt-5.6-luna 1024;", "a summary"}},
                   {"anthropic", {9, "anthropic/v1/messages claude-haiku-5-5;", "compact cumulo anthropic/claude-haiku-5-5 510;", "a summary"}},
                   {"mistral", {9, "mistral/v1/chat/completions mistral-large-4-0;", "compact cumulo mistral/mistral-large-4-0 3542;", "a summary"}},
                   {"zai", {9, "zai/chat/completions glm-5.3-flash;", "compact cumulo zai/glm-5.3-flash 760;", "a summary"}}}},
  };
  return t;
}

std::string joined(const std::vector<std::string>& all) {
  std::string out;
  for (const std::string& s : all) out += s + ";";
  return out;
}

void check(ndtest::Ctx& c, const Medium& m, const Upstream& up, const Cell& want) {
  const std::string at = std::string(m.id) + ", " + up.id + ": ";
  Inst i(up);
  if (!i.why.empty()) return c.eq(i.why, "", at + "the instance starts");
  const std::string read = m.run(i);
  int rounds = 0;
  std::string asked;
  for (size_t k = i.before; k < i.world.all.size(); ++k) {
    const World::Asked& a = i.world.all[k];
    c.ok(a.host == nimbusd::kCumuloHost && !a.path.rfind("/router/", 0), at + "it goes to Cumulo: " + a.host + a.path);
    c.eq(a.keys, std::string("authorization: Bearer ") + kKey + ";", at + "with the Cumulo key and no other");
    c.ok(a.deadlineMs >= 5000 && a.deadlineMs + agent::providers::kRoutedDeadlineSlackMs <= a.timeoutMs,
         at + a.path + " says when to end it: " + std::to_string(a.deadlineMs) + " of " + std::to_string(a.timeoutMs));
    const std::string one = a.path.substr(std::min<size_t>(a.path.size(), 8)) + " " + a.model;
    if (!a.chat) asked += one + ";";
    else ++rounds, c.eq(std::string(up.id) + "/" + one, std::string(up.id) + "/" + up.chat + " " + std::string(up.head).substr(std::string(up.head).find('/') + 1), at + "the conversation");
  }
  c.eqi(rounds, want.rounds, at + "rounds of the conversation");
  c.eqi((long)i.chatMicro, long(want.rounds * up.round), at + "and what they cost");
  c.eq(asked, want.asked, at + "asked beside it");
  c.eq(joined(booked()), want.heard, at + "what the limits heard");
  c.ok(has(read, want.read), at + "\"" + want.read + "\" is read: " + (has(read, want.read) ? "" : read.substr(read.size() > 1200 ? read.size() - 1200 : 0)));
  for (const std::string& s : i.said) c.ok(!has(s, "booked: "), at + "under the picked model: " + s);
  std::string why;
  c.ok(i.world.head.verify(why), at + why);
}

// ---- nothing left out -------------------------------------------------------------------------------------------------------

// The paid calls that no medium above makes on an instance, and why.
const std::map<std::string, const char*>& elsewhere() {
  static const std::map<std::string, const char*> m = {
      {"wire", "a request that got no answer, by an estimate (test_cumulo_sub_spend)"},
      {"vision-native", "a photo in the conversation itself is part of its round"},
      {"url-fetch", "the check of a fetched page: a device's only"},
      {"search", "only asked whether it may run; a search over Cumulo is booked with the helpers (sub)"},
      {"dream", "retired"},
      {"routine", "a conversation round on the helper's model, booked as one (test_engine2_z9)"},
      {"wakeup", "a round in its chat, booked as one"},
      {"moderation", "a device's only, with a Mistral key"},
  };
  return m;
}

void complete(ndtest::Ctx& c) {
  std::printf("  nothing is left out\n");
  std::map<std::string, bool> ids;
  uint32_t abilities = 0;
  for (const Medium& m : kMedia) ids[m.id] = true, abilities |= o::abilityBit(m.ability);
  for (const auto& row : cells()) c.ok(ids.count(row.first) == 1, row.first + ": a row needs its medium");
  for (uint8_t a = 0; a <= uint8_t(o::Ability::Chat); ++a) c.ok((abilities & o::abilityBit(o::Ability(a))) != 0, "ability " + std::to_string(a) + " has a medium");
  for (const o::ProviderSlot& s : o::kProviderSlots) {
    bool there = std::string(s.slug) == "cumulo";
    for (const Upstream& u : kUpstreams) there = there || std::string(s.slug) == u.id;
    c.ok(there, std::string(s.slug) + ": a service has its column");
  }
  for (int k = 0; k < o::kSpendSeamCount; ++k) {
    const std::string slug = o::spendSeamSlug(o::SpendSeam(k));
    c.ok(seams().count(slug) != elsewhere().count(slug), slug + ": heard here, or named with its reason, not both");
  }
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "every medium with only a Cumulo key";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  for (const Medium& m : kMedia) {
    std::printf("  %s\n", m.id);
    const auto row = cells().find(m.id);
    for (const Upstream& up : kUpstreams) {
      if (row == cells().end() || !row->second.count(up.id)) c.ok(false, std::string(m.id) + " has no row for " + up.id);
      else check(c, m, up, row->second.at(up.id));
    }
  }
  complete(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
