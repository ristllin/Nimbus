// test_hosted_day_one - lane E2-DAY1: whatever a person asks for on Telegram works in the first message after the Cumulo
// key is there, with no setting touched. The whole daemon runs (day_one_rig.h); Telegram, Cumulo and the model are a server
// on this machine. Each line below is one wish, tried on a fresh instance of each start:
//   created  the key came with the instance;  page  it was saved on the page just before;  v5.2.1, v6.5  the instance was
//   updated with that release's files and its key;  later  the instance had run without a key and had answered so;
//   member  a second person the owner let in writes, before the owner ever did.
// Checked is what reaches Telegram. Then: the prices, the spoken replies and /voice, /start, no credit or too little of it,
// a list that cannot be read, and messages that come in other ways: two at once, an album, a group, before the start.
#define main nimbusd_main
#include "../src/main.cpp"
#undef main

#include <sys/wait.h>

#include <ctime>

#include "day_one_rig.h"
#include "office_files.h"

namespace {

using namespace dayone;
namespace o = nimbus::orch;

enum class Start { Created, Page, Old52, Old65, Later, Member };
struct StartRow {
  Start start;
  const char* name;
};
const StartRow kStarts[] = {{Start::Created, "created"}, {Start::Page, "page"}, {Start::Old52, "v5.2.1"}, {Start::Old65, "v6.5"}, {Start::Later, "later"}, {Start::Member, "member"}};

// What an instance of an earlier release left on its volume: the owner's chat, and the settings as that release wrote them.
std::string told65() {   // v6.5.0 told search, pictures and voice notes over Cumulo; spoken replies were never switched on
  uint32_t abil = 0;
  for (o::Ability a : {o::Ability::Search, o::Ability::ImageMake, o::Ability::VoiceIn}) abil = o::withTold(abil, a, o::Who::Cumulo, true);
  return std::to_string(abil);
}
const char kSettings52[] = R"({"orchHost":"","provPrio":"mistral,openai,anthropic","subPrio":"","devTz":"","day_starts":"","directive":"","devName":"Nimbus","toolLoop":true,"trace":true)";
void olderFiles(Daemon& d, const std::string& more) {
  nimbusd::fsutil::mkdirs(d.dir + "/mem");
  nimbusd::TelegramAccess access(d.dir + "/mem");
  std::string err;
  (void)access.approve(kChat, "Ann", err);
  (void)access.setRole(kChat, o::Role::Admin, err);
  d.write("mem/settings.json", std::string(kSettings52) + more + "}");
}

struct Day {
  World w;
  Daemon d;
  explicit Day(Start s, const std::string& tag = "day1") : d(w, tag) { begin(s); }
  void begin(Start s) {
    if (s == Start::Created || s == Start::Member) d.start(kKey), d.pairs();
    if (s == Start::Member) d.pairs(kMember, /*owner=*/false), w.writer = kMember, greeted(kMember);
    if (s == Start::Page) d.start(nullptr), d.pairs(), (void)d.setsKey();
    if (s == Start::Old52) olderFiles(d, ""), d.start(kKey);
    if (s == Start::Old65) olderFiles(d, ",\"quiet_end\":\"\",\"abil\":" + told65()), d.start(kKey);
    if (s != Start::Later) return;
    d.start(nullptr);
    d.pairs();
    w.writes("Hello?");
    (void)w.await([this] { return !w.sent.empty(); });
    nimbusd::vclock::advance(300);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));   // idle steps of the engine thread
    (void)d.setsKey();
  }
  void greeted(const std::string& chat) {
    (void)w.await([&] {
      for (const Sent& s : w.sent)
        if (s.chat == chat) return true;
      return false;
    });
  }
  void photo(const std::string& caption) {
    w.file("P1", kPhoto);
    w.comes("\"photo\":[{\"file_id\":\"P1\",\"width\":9,\"height\":9}],\"caption\":" + quoted(caption));
  }
  void voice() {
    w.file("F1", "OggS" + std::string(3000, 'v'));
    w.comes("\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":3}");
  }
  void document(const std::string& name, const std::string& bytes, const std::string& caption) {
    w.file("D1", bytes);
    w.comes("\"document\":{\"file_id\":\"D1\",\"file_name\":" + quoted(name) + ",\"file_size\":" + std::to_string(bytes.size()) + "},\"caption\":" + quoted(caption));
  }
  bool turnHas(const std::string& what) { return has(w.request(), what); }   // the model read it in its last round
};

// ---- the lines ---------------------------------------------------------------------------------------------------------

bool web(Day& x) {
  x.w.script({call("web_search", R"({"query":"when did the bridge open"})"), say("It opened on 3 May.")});
  x.w.writes("When did the new bridge open?");
  return x.w.gets("text", "It opened on 3 May.") && x.turnHas("The bridge opened on 3 May 2026.");
}
bool picture(Day& x) {
  x.w.script({more("image_generate", R"({"prompt":"A red cat"})"), sendOf("photo", "images"), say("Here is your cat.")});
  x.w.writes("Make me a picture of a red cat.");
  return x.w.gets("text", "Here is your cat.") && x.w.gets("photo", kPicture, 50);
}
bool photo(Day& x) {
  x.w.script({say("A fig tree.")});
  x.photo("What is this?");
  return x.w.gets("text", "A fig tree.") && x.turnHas(base64(kPhoto));
}
bool voiceNote(Day& x) {
  x.w.script({say("Every second day.")});
  x.voice();
  return x.w.gets("text", "Every second day.") && x.turnHas("When do the figs want water?");
}
bool spoken(Day& x) {
  x.w.script({call("send", R"({"kind":"voice","text":"The figs want water every second day."})"), say("I said it.")});
  x.w.writes("Answer me with your voice: when do the figs want water?");
  return x.w.gets("text", "I said it.") && x.w.gets("voice", kClip, 50);
}
bool makesPdf(Day& x) {
  x.w.script({more("pdf_write", R"({"path":"documents/offer.pdf","title":"Offer","text":"An offer for a shed"})"), sendOf("file", "documents"), say("The offer is there.")});
  x.w.writes("Make a PDF of the offer.");
  return x.w.gets("text", "The offer is there.") && x.w.gets("document", ".pdf", 50);
}
bool sandbox(Day& x, const std::string& file, const std::string& kind, const std::string& folder) {
  x.w.madeFile = file;
  x.w.script({more("run_code", "{\"code\":\"print(1)\"}"), sendOf(kind, folder), say("Made.")});
  x.w.writes("Make it from these numbers: 1, 2, 3.");
  return x.w.gets("text", "Made.") && x.w.gets(kind == "file" ? "document" : kind, file.substr(file.find('.')), 50);
}
bool chart(Day& x) { return sandbox(x, "chart.png", "photo", "images"); }
bool excel(Day& x) { return sandbox(x, "table.xlsx", "file", "documents"); }

// A file that is sent is read, and stays under Files.
bool reads(Day& x, const std::string& name, const std::string& bytes, const std::string& words) {
  x.w.script({[](const std::string& q) { return sp::call("read_file", "{\"path\":\"" + fileIn(q, "inbox") + "\"}"); }, say("I read it.")});
  x.document(name, bytes, "What does it say?");
  if (!x.w.gets("text", "I read it.") || !x.turnHas(words)) return false;
  return has(x.d.page("GET", "/api/files/list?project=inbox").second, name.substr(name.rfind('.')));
}
std::string excelFile() {
  return ndtest::zipOf({{"xl/workbook.xml", "<workbook><sheets><sheet name=\"S\" r:id=\"a\"/></sheets></workbook>"},
                        {"xl/_rels/workbook.xml.rels", ndtest::rels({{"a worksheet", "worksheets/s.xml"}})},
                        {"xl/worksheets/s.xml", "<worksheet><row><c t=\"inlineStr\"><is><t>An offer for a shed</t></is></c></row></worksheet>"}});
}
std::string slidesFile() {
  return ndtest::zipOf({{"ppt/presentation.xml", "<p:presentation><p:sldIdLst><p:sldId id=\"256\" r:id=\"a\"/></p:sldIdLst></p:presentation>"},
                        {"ppt/_rels/presentation.xml.rels", ndtest::rels({{"a slide", "slides/s.xml"}})},
                        {"ppt/slides/s.xml", "<p:sld><p:sp><p:txBody><a:p><a:r><a:t>An offer for a shed</a:t></a:r></a:p></p:txBody></p:sp></p:sld>"}});
}
const char kShed[] = "An offer for a shed";
bool readsPdf(Day& x) { return reads(x, "offer.pdf", "%PDF-1.7 offer", kShed); }
bool readsWord(Day& x) { return reads(x, "offer.docx", ndtest::wordFile(kShed), kShed); }
bool readsExcel(Day& x) { return reads(x, "offer.xlsx", excelFile(), kShed); }
bool readsSlides(Day& x) { return reads(x, "offer.pptx", slidesFile(), kShed); }
bool readsCsv(Day& x) { return reads(x, "offer.csv", "what,sum\nAn offer for a shed,700\n", kShed); }
bool readsText(Day& x) { return reads(x, "offer.txt", "An offer for a shed\n", kShed); }

bool saves(Day& x) {
  x.w.script({call("write_file", R"({"path":"notes/shopping.txt","content":"figs, bread\n"})"), say("Saved.")});
  x.w.writes("Save this as shopping.txt: figs, bread");
  if (!x.w.gets("text", "Saved.")) return false;
  x.w.script({call("send", R"({"kind":"file","path":"notes/shopping.txt"})"), say("There you go.")});
  x.w.writes("Send me that file again.");
  return x.w.gets("text", "There you go.") && x.w.gets("document", "shopping.txt", 50);
}
std::string inMinutes(int n) {
  const time_t at = nimbusd::vclock::now() + 60 * n;
  struct tm g{};
  gmtime_r(&at, &g);
  char when[20];
  (void)std::strftime(when, sizeof when, "%Y-%m-%d %H:%M", &g);
  return when;
}
bool reminds(Day& x) {
  x.w.script({call("schedule", "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + inMinutes(20) + "\",\"text\":\"Water the figs\"}"), say("I will.")});
  x.w.writes("Remind me in twenty minutes to water the figs.");
  if (!x.w.gets("text", "I will.")) return false;
  x.w.script({say("Time to water the figs.")});
  x.w.forget();
  nimbusd::vclock::advance(1300);
  return x.w.gets("text", "ater the figs", 9000);
}
bool remembers(Day& x) {
  x.w.script({call("note", R"({"op":"set","key":"figs","value":"The figs want rain water.","pin":true})"), say("Noted.")});
  x.w.writes("Remember that the figs want rain water.");
  if (!x.w.gets("text", "Noted.")) return false;
  x.w.writes("/clear yes");
  if (!x.w.gets("text", "onversation")) return false;
  x.w.script({say("Rain water.")});
  x.w.writes("What do the figs want?");
  return x.w.gets("text", "Rain water.") && x.turnHas("The figs want rain water.");
}
bool helper(Day& x) {
  x.w.script({[](const std::string& q) { return sp::call("agent_start", "{\"name\":\"look\",\"task\":\"Read it and say what it asks for.\",\"files\":[\"" + fileIn(q, "inbox") + "\"]}"); },
              say("A helper reads it."), say("It asks for water.")});
  x.document("notes.txt", "Water the figs on Sunday.\n", "Let a helper read this.");
  if (!x.w.gets("text", "A helper reads it.") || !x.w.gets("text", "It asks for water.", 9000)) return false;
  std::lock_guard<std::mutex> lk(x.w.mu);
  return !x.w.helpers.empty() && has(x.w.helpers[0], "Water the figs on Sunday.");
}
bool help(Day& x) {
  x.w.writes("/help");
  return x.w.gets("text", "/help") && x.w.gets("text", "/clear", 50);
}
// Three lines of what it can do here, and three examples.
bool starts(Day& x) {
  x.w.writes("/start");
  return x.w.gets("text", "pictures") && x.w.gets("text", "Try one of these", 50) && !has(x.w.all(), "There is no /");
}

// `owners`: a reminder is set by the owner alone, and nobody else is offered one (case hello).
struct Line {
  const char* name;
  bool (*works)(Day&);
  bool owners = false;
};
const Line kLines[] = {
    {"a question for the web", web},     {"a picture is made", picture},       {"a photo with a question", photo},
    {"a voice note", voiceNote},         {"an answer by voice", spoken},       {"a PDF is made", makesPdf},
    {"a chart", chart},                  {"an Excel file", excel},             {"reads .pdf", readsPdf},
    {"reads .docx", readsWord},          {"reads .xlsx", readsExcel},          {"reads .pptx", readsSlides},
    {"reads .csv", readsCsv},            {"reads .txt", readsText},            {"saves, sends again", saves},
    {"reminds", reminds, true},                {"remembers", remembers},             {"a helper with a file", helper},
    {"/help", help},                     {"/start", starts},
};

void caseLines(ndtest::Ctx& c, const StartRow& s, const char* only) {
  std::printf("  (a) every wish as the first message after the key: %s\n", s.name);
  for (const Line& l : kLines) {
    if ((only && !has(l.name, only)) || (l.owners && s.start == Start::Member)) continue;
    Day x(s.start);
    const bool works = l.works(x);
    std::string went = x.w.all();
    c.ok(works, std::string(l.name) + ", " + s.name + (works ? "" : ": " + went));
    if (l.works == readsPdf) c.eqi(int(x.w.to("/code/run")), 1, "one paid run for one PDF");
  }
}

// (b) No credit, and credit that ends in the middle of a turn: one true sentence that says how it goes on. Added again, the
// next message finds all of it open, though Cumulo's list had said closed.
const char kTopUp[] = "your Cumulo credit has run out. Add credits at app.cumulo-nimbus.ai.";
void caseCredit(ndtest::Ctx& c) {
  std::printf("  (b) the credit\n");
  for (const StartRow& s : kStarts) {
    Day x(s.start);
    x.w.set([](World& w) { w.modelStatus = 402, w.abilities = closedList(); });
    x.w.writes("When did the bridge open?");
    const bool member = s.start == Start::Member;   // the account is the owner's, so he is told to ask him
    c.ok(x.w.gets("text", member ? "let the person who set up this Nimbus know" : kTopUp) && x.w.count("text", "redit has run out", x.w.writer) == (member ? 0u : 1u),
         std::string("none left, ") + s.name + ": " + x.w.all(x.w.writer));
  }
  {
    Day x(Start::Created);   // the list still says open, the wallet is empty
    x.w.set([](World& w) { w.modelStatus = 402; });
    x.w.file("F1", "OggS" + std::string(3000, 'v'));
    x.w.comes("\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":3}");
    c.ok(x.w.gets("text", "Cumulo credit ran out. Add credits at app.cumulo-nimbus.ai."), "a voice note with none left: " + x.w.all());
  }
  Day x(Start::Created);
  x.w.set([](World& w) { w.creditEnds = true; });
  x.w.script({call("web_search", R"({"query":"bridge"})"), say("never")});
  x.w.writes("When did the bridge open?");
  c.ok(x.w.gets("text", kTopUp) && x.w.count("text", "credit has run out") == 1, "it ends in the middle: " + x.w.all());
  x.w.set([](World& w) { w.abilities = closedList(); });
  nimbusd::vclock::advance(3700);   // the hourly read finds it closed
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  x.w.set([](World& w) { w.creditEnds = false, w.modelStatus = 0, w.abilities = wholeList(); });
  nimbusd::vclock::advance(900);    // the head is asked again a quarter of an hour after a refusal
  c.ok(picture(x), "credit was added: a picture at once: " + x.w.all());
}

// (b3) Lane E2-CURA: a routine that finds the wallet empty. Nobody is in the chat to see it fail: its owner reads once a day which
// one and why, and the page shows the reason, until it is answered again.
void caseRoutineCredit(ndtest::Ctx& c) {
  std::printf("  (b3) a routine without credit\n");
  const auto next = [](Day& x, uint32_t s, size_t asked) {   // its next time has come; the model is asked once more
    nimbusd::vclock::advance(s);
    return x.w.await([&] { return x.w.asked.size() + x.w.helpers.size() > asked; }, 8000);
  };
  const auto asks = [](Day& x) {
    std::lock_guard<std::mutex> lk(x.w.mu);
    return x.w.asked.size() + x.w.helpers.size();
  };
  Day x(Start::Created);
  x.greeted(kChat);
  const uint64_t day = nimbusd::vclock::epoch() % 86400;
  nimbusd::vclock::advance(day <= 12 * 3600 ? 12 * 3600 - day : 86400 - (day - 12 * 3600));   // noon: no quiet hours
  const std::string made = x.d.page("POST", "/api/loops", std::string("action=create&name=Figs&prompt=Say+how+the+figs+are&chatId=") + kChat +
                                                              "&schedule=%7B%22kind%22%3A%22interval%22%2C%22every_seconds%22%3A21600%7D").second;
  c.ok(has(made, "\"ok\":true"), "a routine every six hours: " + made);
  x.w.set([](World& w) { w.modelStatus = 402; });
  x.w.forget();
  size_t n = asks(x);
  c.ok(next(x, 21700, n), "it came up and the model was asked");
  const char kLine[] = "The routine \"Figs\" didn't run: your Cumulo credit has run out. Add credits at app.cumulo-nimbus.ai.";
  c.ok(x.w.gets("text", kLine) && x.w.count("text", "The routine \"Figs\"") == 1, "its owner reads which one and why: " + x.w.all());
  (void)x.w.await([&x] { return false; }, 300);
  const std::string list = x.d.page("GET", "/api/loops").second;
  c.ok(has(list, "\"lastResult\":\"skipped\"") && has(list, "\"why\":\"The last run didn't happen: your Cumulo credit has run out. Add credits at app.cumulo-nimbus.ai."),
       "the page shows the reason: " + list);
  for (int k = 0; k < 2; ++k) n = asks(x), (void)next(x, 21700, n);
  (void)x.w.await([&x] { return false; }, 300);
  c.ok(x.w.count("text", "The routine \"Figs\"") == 1, "not at each run: " + x.w.all());
  for (int k = 0; k < 2; ++k) n = asks(x), (void)next(x, 21700, n);
  c.ok(x.w.await([&x] { return std::count_if(x.w.sent.begin(), x.w.sent.end(), [](const Sent& s) { return has(s.text, "The routine \"Figs\""); }) == 2; }),
       "again a day later: " + x.w.all());
  x.w.set([](World& w) { w.modelStatus = 0; });
  nimbusd::vclock::advance(900);   // a refused head is asked again a quarter of an hour later
  n = asks(x);
  c.ok(next(x, 21700, n), "credit was added: it runs");
  for (int k = 0; k < 300 && has(x.d.page("GET", "/api/loops").second, "didn't happen"); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  c.ok(!has(x.d.page("GET", "/api/loops").second, "didn't happen"), "and the page shows no old reason: " + x.d.page("GET", "/api/loops").second);
}

// (b4) Round 3 of E2-REL660, ruling 749: after the move to this release nothing of a service's tools is stored yet. A routine that
// comes up before he writes reads the list itself and has his service, as it had before.
std::string servicesIn(const std::string& request) {
  JsonDocument d;
  (void)deserializeJson(d, request);
  std::string out;
  for (JsonObjectConst t : d["tools"].as<JsonArrayConst>())
    if (std::string(t["type"] | "") == "mcp") out += std::string(t["server_url"] | "") + " ";
  return out.empty() ? "none" : out;
}
void caseRoutineServices(ndtest::Ctx& c) {
  std::printf("  (b4) a routine before the first message after the move\n");
  const char kInit[] = R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"s","version":"1"}}})";
  const char kList[] = R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"find_ticket","description":"Finds.","inputSchema":{"type":"object"},"annotations":{"readOnlyHint":true}}]}})";
  World w;
  w.other = [&w, &kInit, &kList](const ndtest::FakeRouter::Seen& s, ndtest::FakeRouter::Answer& a) {
    if (has(s.path, "/git.service.com/"))
      return a = has(s.body, "\"initialize\"") ? World::Answer{200, kInit} : has(s.body, "tools/list") ? World::Answer{200, kList} : World::Answer{202, ""}, true;
    if (!has(s.path, "/api.openai.com/")) return false;
    if (ends(s.path, "/models")) return a = {200, R"({"object":"list","data":[{"id":"gpt-5.6","object":"model","owned_by":"openai"}]})"}, true;
    if (ends(s.path, "/responses")) return a = w.ofModel(s), true;
    return a = ends(s.path, "/embeddings") ? w.toCumulo(s) : World::Answer{200, "{}"}, true;
  };
  Daemon d(w, "day1s");
  d.openai = "sk-own-openai-1111111111";
  d.start(nullptr);
  d.pairs();
  (void)w.await([&w] { return !w.sent.empty(); });
  const uint64_t day = nimbusd::vclock::epoch() % 86400;
  nimbusd::vclock::advance(day <= 12 * 3600 ? 12 * 3600 - day : 86400 - (day - 12 * 3600));   // noon: no quiet hours
  const std::string stored = d.page("POST", "/api/connectors", "patch=%7B%22name%22%3A%22github%22%2C%22type%22%3A%22github%22%2C%22prov%22%3A%22openai%22%2C%22kind%22%3A%22mcp%22%2C%22en%22%3A1%2C"
                                                               "%22url%22%3A%22https%3A%2F%2Fgit.service.com%2Fmcp%22%2C%22tok%22%3A%22T0KEN-abcdefgh%22%7D").second;
  const std::string made = d.page("POST", "/api/loops", std::string("action=create&name=Tickets&prompt=List+my+tickets&chatId=") + kChat +
                                                            "&schedule=%7B%22kind%22%3A%22interval%22%2C%22every_seconds%22%3A21600%7D").second;
  c.ok(has(stored, "\"ok\":true") && has(made, "\"ok\":true"), "a service given to his AI provider, and a routine every six hours: " + stored + made);
  w.writes("/loop grants on");
  (void)w.await([] { return false; }, 500);
  d.stop();
  for (const char* f : {"/mem/app_log.txt", "/mem/app_tools.txt"}) (void)std::remove((d.dir + f).c_str());   // v5.2.1 kept none
  d.start(nullptr);
  for (const char* run : {"the first run", "the next one"}) {
    w.forget();
    w.script({say("No open tickets.")});
    nimbusd::vclock::advance(21700);
    (void)w.await([&w] { return !w.asked.empty(); }, 8000);
    c.eq(servicesIn(w.request()), "https://git.service.com/mcp ", std::string(run) + ", and he has not written: his service is in the request");
    (void)w.gets("text", "No open tickets.", 3000);
  }
  c.eqi(int(w.to("/mcp")), 0, "...and a list that is known is not read again");
}

// (b2) Too little credit for one ability while the model itself still answers, and a wallet that ends there. The owner gets the
// reason in words and the way to add credit, never Cumulo's code; another person hears nothing of the account.
std::string lastResult(const std::string& request) {   // what the newest tool call brought
  const size_t at = request.rfind("function_call_output");
  return at == std::string::npos ? std::string() : request.substr(at, 1500);
}
void smallCredit(ndtest::Ctx& c, bool owner, const char* refusal) {
  const auto readsIt = [](const std::string& q) { return sp::call("read_file", "{\"path\":\"" + fileIn(q, "inbox") + "\"}"); };
  const std::vector<std::pair<std::string, Round>> kinds = {
      {"a search", call("web_search", R"({"query":"bridge"})")}, {"a picture", more("image_generate", R"({"prompt":"A red cat"})")},
      {"code", more("run_code", "{\"code\":\"print(1)\"}")},    {"a PDF", readsIt},
      {"a spoken reply", call("send", R"({"kind":"voice","text":"Hello"})")}};
  const char kWhere[] = "app.cumulo-nimbus.ai";
  const std::string at = std::string(refusal == kTooSmall ? ", too little left, " : ", none left, ") + (owner ? "the owner" : "a member");
  for (const auto& kind : kinds) {
    Day x(owner ? Start::Created : Start::Member);
    x.w.set([refusal](World& w) { w.abilityRefusal = refusal; });
    x.w.script({kind.second, say("SAID.")});
    x.w.forget();
    if (kind.first == "a PDF") x.document("offer.pdf", "%PDF-1.7 offer", "What does it say?");
    else x.w.writes("Do it.");
    const bool came = x.w.gets("text", "SAID.");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const std::string tool = lastResult(x.w.request()), heard = x.w.all(x.w.writer);
    const bool named = has(tool, kWhere) && !has(tool + heard, "insufficient_credits");
    const bool silent = !has(tool + heard, kWhere) && !has(tool + heard, "redit") && !has(tool + heard, "insufficient");
    c.ok(came && (owner ? named : silent), kind.first + at + ": " + tool.substr(0, 400) + "\n" + heard);
  }
  Day x(owner ? Start::Created : Start::Member);
  x.w.set([refusal](World& w) { w.abilityRefusal = refusal; });
  x.voice();
  c.ok(x.w.gets("text", owner ? kWhere : "I can't listen to voice notes right now. Please type it.") && (owner || !has(x.w.all(kMember), "redit")),
       "a voice note" + at + ": " + x.w.all(x.w.writer));
}
void caseSmallCredit(ndtest::Ctx& c) {
  std::printf("  (b2) too little credit for one ability\n");
  for (const bool owner : {true, false})
    for (const char* refusal : {kTooSmall, kNoCredit}) smallCredit(c, owner, refusal);
}
// Cumulo's list alone says that it is closed.
void caseListClosed(ndtest::Ctx& c) {
  std::printf("  (b3) a voice note, and the list has it closed\n");
  struct Closed {
    const char* reason;
    const char* says;
  };
  for (const Closed& k : {Closed{"insufficient_credits", "right now: Cumulo Nimbus is out of credit. Add credits at app.cumulo-nimbus.ai."},
                          Closed{"funding_cap_reached", "right now: Cumulo has closed that for now"}, Closed{"native_tool_disabled", "Cumulo has closed that for now"}}) {
    Day x(Start::Created);   // nothing was refused yet
    x.w.set([&k](World& w) { w.abilities = closedList(k.reason); });
    nimbusd::vclock::advance(6 * 3600 + 60);   // the list is read again
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    x.w.forget();
    x.voice();
    c.ok(x.w.gets("text", k.says), std::string("a voice note, the list says ") + k.reason + ": " + x.w.all());
  }
}

// (c) The prices: in one message, before the answer, once; told to the owner, also when a member wrote first.
void casePrices(ndtest::Ctx& c) {
  std::printf("  (c) the prices\n");
  for (const StartRow& s : kStarts) {
    Day x(s.start);
    x.w.script({say("It is three."), say("It is four.")});
    x.w.writes("What time is it?");
    (void)x.w.gets("text", "It is three.");
    x.w.writes("And now?");
    (void)x.w.gets("text", "It is four.");
    const bool whole = s.start == Start::Old65 || (x.w.count("text", "A search costs about 2 credits") == 1 && x.w.count("text", "A picture costs about 2") == 1);
    c.ok(whole && x.w.count("text", "about 11 credits a minute") == 1 && x.w.count("text", "A run costs about 5 credits") == 1 &&
             x.w.place("A run costs") == x.w.place("about 11 credits") && x.w.place("A run costs") < x.w.place("It is three."),
         std::string(s.name) + ": every new price in one message, ahead of the answer: " + x.w.all());
    if (s.start != Start::Created) continue;
    x.d.stop();
    x.w.forget();
    x.d.start(kKey);
    x.w.script({say("It is five.")});
    x.w.writes("And now?");
    c.ok(x.w.gets("text", "It is five.") && !x.w.count("text", "credits"), "never again after a restart: " + x.w.all());
  }
  {
    Day x(Start::Created);
    x.d.pairs("777", /*owner=*/false);
    x.w.script({call("web_search", R"({"query":"bridge"})"), say("On 3 May.")});
    x.w.writes("When did the bridge open?", "777");
    c.ok(x.w.gets("text", "On 3 May.") && x.turnHas("The bridge opened on 3 May 2026.") && x.w.count("text", "A search costs") == 1 &&
             !x.w.count("text", "credits", "777"),
         "a member writes first: it works, and the owner reads the price: " + x.w.all());
  }
}
// The message with the prices finds no chat, or does not go out.
void casePricesOwed(ndtest::Ctx& c) {
  std::printf("  (c2) the prices, told late\n");
  {
    World w;
    Daemon d(w, "day1p");
    d.start(kKey);
    nimbusd::vclock::advance(120);   // an hour on the page before anybody is on Telegram: told there
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    d.pairs();
    w.script({say("It is three.")});
    w.writes("What time is it?");
    c.ok(w.gets("text", "It is three.") && w.count("text", "A search costs about 2 credits") == 1, "told on the page alone: told on Telegram as well, once: " + w.all());
  }
  {
    Day x(Start::Created);
    x.greeted(kChat);
    x.w.set([](World& w) { w.unsent = "credits", w.unsentTimes = 1; });
    x.w.script({say("It is three.")});
    x.w.writes("What time is it?");
    c.ok(x.w.gets("text", "It is three.") && x.w.count("text", "A search costs") == 1 && x.w.place("A search costs") < x.w.place("It is three."),
         "the message with the prices did not go out at first: sent again before the answer: " + x.w.all());
  }
  {
    Day x(Start::Created);
    x.greeted(kChat);
    x.w.set([](World& w) { w.unsent = "credits"; });
    x.w.script({say("It is three.")});
    x.w.writes("What time is it?");
    c.ok(x.w.gets("text", "It is three.") && !x.w.count("text", "A search costs"), "it does not go out at all");
    x.d.stop();
    x.w.set([](World& w) { w.unsent.clear(); });
    x.d.start(kKey);
    x.w.script({say("It is four."), say("It is five.")});
    x.w.writes("And now?");
    c.ok(x.w.gets("text", "It is four.") && x.w.count("text", "A search costs") == 1 && x.w.place("A search costs") < x.w.place("It is four."),
         "after a restart it is told: " + x.w.all());
    x.w.writes("And now?");
    (void)x.w.gets("text", "It is five.");
    nimbusd::vclock::advance(120);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    c.ok(x.w.count("text", "A search costs") == 1, "once: " + x.w.all());
  }
}

// (c4) Lane E2-CURF: an instance moved at two in the morning. What it has to say by itself, the prices and the monthly limit, waits
// for the end of his quiet hours; he who writes before that reads it as by day.
void toHour(unsigned hour) {
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  nimbusd::vclock::advance((86400 + hour * 3600 - nimbusd::vclock::epoch() % 86400) % 86400);   // these daemons run on UTC
}
void casePricesAtNight(ndtest::Ctx& c) {
  std::printf("  (c4) moved at two in the morning\n");
  const auto said = [](Day& x) { return x.w.count("text", "A search costs about 2 credits") + x.w.count("text", "monthly limit"); };
  const auto wait = [](Day& x, int ms) { (void)x.w.await([] { return false; }, ms); };
  {
    toHour(2);
    Day x(Start::Old52);
    const std::string made = x.d.page("POST", "/api/loops", std::string("action=create&name=Figs&prompt=Say+how+the+figs+are&chatId=") + kChat +
                                                                "&schedule=%7B%22kind%22%3A%22interval%22%2C%22every_seconds%22%3A7200%7D").second;
    c.ok(has(made, "\"ok\":true"), "a routine every two hours: " + made);
    wait(x, 1200);
    for (unsigned h = 3; h < 9; ++h) toHour(h), wait(x, 400);
    c.ok(x.w.await([&] { return !x.w.asked.empty() || !x.w.helpers.empty(); }), "the routine ran at night");
    c.eqi((long)said(x), 0, "nobody wrote before nine: nothing came: " + x.w.all());
    toHour(9);
    c.ok(x.w.await([] { return false; }, 1200) || said(x) == 2, "at nine both come, once: " + x.w.all());
    toHour(10), wait(x, 800);
    c.eqi((long)said(x), 2, "and never again");
  }
  toHour(2);
  Day x(Start::Old52);
  wait(x, 1200);
  nimbusd::vclock::advance(300), wait(x, 800);
  c.eqi((long)said(x), 0, "moved at two: nothing came yet");
  x.w.script({say("It is three.")});
  x.w.writes("What time is it?");
  c.ok(x.w.gets("text", "It is three.") && x.w.place("A search costs") < x.w.place("It is three."), "he writes: the prices come ahead of the answer: " + x.w.all());
  (void)x.w.gets("text", "monthly limit", 3000);
  nimbusd::vclock::advance(120), wait(x, 1000);
  c.eqi((long)said(x), 2, "and the limit, each once: " + x.w.all());
}

// The same night, and somebody he let in writes. A command of his asks for nothing that costs: nobody is woken. What the assistant
// answers may cost, so its price is told first; the monthly limit is the owner's own affair and waits for the morning, or for him.
void caseGuestAtNight(ndtest::Ctx& c) {
  std::printf("  (c5) moved at night, and a person he let in writes\n");
  const auto prices = [](Day& x) { return (long)x.w.count("text", "A search costs about 2 credits", kChat); };
  const auto limit = [](Day& x) { return (long)x.w.count("text", "monthly limit", kChat); };
  const auto wait = [](Day& x, int ms) { (void)x.w.await([] { return false; }, ms); };
  toHour(3);
  Day x(Start::Old52);
  x.d.pairs(kMember, /*owner=*/false);
  wait(x, 1200);
  nimbusd::vclock::advance(300), wait(x, 800);
  x.w.writes("/help", kMember);
  c.ok(x.w.await([&x] { return std::count_if(x.w.sent.begin(), x.w.sent.end(), [](const Sent& s) { return s.chat == kMember && has(s.text, "/help"); }) > 0; }), "his /help is answered");
  nimbusd::vclock::advance(60), wait(x, 1000);
  c.eqi(prices(x) + limit(x), 0, "the owner's chat stays silent: " + x.w.all(kChat));
  x.w.script({say("It is three.")});
  x.w.writes("What time is it?", kMember);
  c.ok(x.w.gets("text", "It is three.") && prices(x) == 1 && x.w.place("A search costs") < x.w.place("It is three."), "he asks the assistant: the prices come first: " + x.w.all());
  nimbusd::vclock::advance(60), wait(x, 1000);
  c.eqi(limit(x), 0, "the monthly limit waits: " + x.w.all(kChat));
  x.w.writes("/help");   // the owner himself
  c.ok(x.w.gets("text", "monthly limit", 3000), "until the owner writes, a command too: " + x.w.all(kChat));
  nimbusd::vclock::advance(120), wait(x, 1000);
  c.ok(prices(x) == 1 && limit(x) == 1 && !x.w.count("text", "credits", kMember), "each once, and nothing of it to the other person");
}

// (c6) His own key searches and is refused one day, and he has a Cumulo key whose price for a search he was never told. What the
// changelog's Known limits say: that search fails; the Cumulo key takes over once he was told its price, which is with the next
// message, and at night, when nobody writes, in the morning.
struct TwoKeys {
  World w;
  std::atomic<bool> dead{false};
  Daemon d{w, "day1r"};
  const char* kOver = "A search costs about 2 credits";   // with his own key it costs dollars

  explicit TwoKeys(ndtest::Ctx& c) {
    w.other = [this](const ndtest::FakeRouter::Seen& s, ndtest::FakeRouter::Answer& a) { return answers(s, a); };
    toHour(12);
    d.openai = "sk-own-openai-1111111111";
    d.start(kKey);
    d.pairs();
    (void)w.await([this] { return !w.sent.empty(); });
    (void)d.page("POST", "/api/orch", "orchHost=cumulo");
    w.script({search(), say("First done.")});
    w.writes("When did the bridge open?");
    c.ok(w.gets("text", "First done.") && works() && !w.count("text", kOver), "his own key searches: " + w.all());
  }
  bool answers(const ndtest::FakeRouter::Seen& s, ndtest::FakeRouter::Answer& a) {
    if (has(s.path, "/router/openai/v1/responses") && !has(s.body, "\"type\":\"web_search")) return a = w.ofModel(s), true;   // a routine's too
    if (!has(s.path, "/api.openai.com/")) return false;
    if (dead) return a = {401, R"({"error":{"message":"Incorrect API key","code":"invalid_api_key"}})"}, true;
    if (ends(s.path, "/models")) return a = {200, R"({"object":"list","data":[{"id":"gpt-5.6","object":"model","owned_by":"openai"}]})"}, true;
    return a = w.toCumulo(s), true;
  }
  static Round search() { return call("web_search", R"({"query":"bridge"})"); }
  bool works() { return has(w.request(), "The bridge opened on 3 May"); }
  bool told() { return w.count("text", kOver) == 1; }
};

void caseRefusedByDay(ndtest::Ctx& c) {
  std::printf("  (c6) a key is refused while it is in use\n");
  TwoKeys x(c);
  x.dead = true;
  x.w.script({x.search(), x.search(), say("Second done.")});
  x.w.writes("And the other bridge?");
  c.ok(x.w.gets("text", "Second done.") && !x.works(), "refused: this answer has no search");
  x.w.forget();
  x.w.script({x.search(), say("Third done.")});
  x.w.writes("Again?");
  c.ok(x.w.gets("text", "Third done.") && x.works() && x.told() && x.w.place(x.kOver) < x.w.place("Third done."), "the next message has, after its price: " + x.w.all());
}

void caseRefusedAtNight(ndtest::Ctx& c) {
  std::printf("  (c6) ...by a routine at night\n");
  TwoKeys x(c);
  (void)x.d.page("POST", "/api/loops", std::string("action=create&name=News&prompt=Search+the+news&chatId=") + kChat +
                                           "&schedule=%7B%22kind%22%3A%22interval%22%2C%22every_seconds%22%3A7200%7D");
  x.w.writes("/loop grants on");
  (void)x.w.await([] { return false; }, 600);
  toHour(22);
  x.dead = true;
  for (const unsigned hour : {1u, 3u, 7u, 10u}) {
    x.w.forget();
    x.w.script({x.search(), say("Here is the news.")});
    toHour(hour);
    (void)x.w.await([&x] { return x.w.asked.size() >= 2; }, 2500);
    (void)x.w.await([] { return false; }, 300);
    if (hour < 9) c.ok(!x.works() && x.w.sent.empty(), "the routine finds no search, and nobody is woken at " + std::to_string(hour) + ": " + x.w.all());
  }
  c.ok(x.w.await([&x] { return !x.w.sent.empty() && x.w.asked.size() >= 2; }) && x.works() && x.told(), "in the morning it does, and he was told the price: " + x.w.all());
}

// (c3) On the page the message with the prices is one of its own: never the answer of the question it came with (lane E2-CURC).
std::string field(const std::string& body, const char* name) {
  JsonDocument d;
  (void)deserializeJson(d, body);
  return d[name].as<std::string>();
}
void casePricesOnPage(ndtest::Ctx& c) {
  std::printf("  (c3) the prices on the page\n");
  for (const Start s : {Start::Created, Start::Old52}) {
    Day x(s);
    std::string turn, early;
    x.w.script({[&](const std::string&) {   // the page asks for its answer while the model still writes it
                  early = x.d.page("GET", "/api/chat?turn=" + turn).second;
                  return sp::say("It is three.");
                },
                say("It is four.")});
    x.w.set([&](World&) { turn = field(x.d.page("POST", "/api/chat", "text=What+time+is+it%3F").second, "turn"); });
    std::string got;
    for (int k = 0; k < 300 && field(got, "done") != "true"; ++k) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      got = x.d.page("GET", "/api/chat?turn=" + turn).second;
    }
    c.eq(field(early, "reply"), "", "while the model writes there is no answer yet: " + early);
    c.eq(field(got, "reply"), "It is three.", "the question reads its own answer");
    const std::string page = x.d.page("GET", "/api/mem/episodic?limit=50").second;
    c.ok(has(page, "A search costs about 2 credits") && has(page, "It is three."), "the prices stand in the chat as a message of their own: " + page);
    c.ok(std::atoi(field(got, "async").c_str()) > 0, "and an open page is told to read the chat again: " + got);
    (void)x.d.page("POST", "/api/chat", "text=And+now%3F");
    (void)x.w.await([&] { return x.w.asked.size() == 2; });
    c.ok(x.turnHas("It is three.") && !x.turnHas("A search costs about"), "the model never reads them as something it answered");
  }
}
// (d) Spoken replies: open with the key, on request; /voice; what the owner chose stands.
const char kFigs[] = "The figs want water every second day.";
size_t voiceNotes(Day& x, std::vector<Round> rounds, int waitMs = 600) {   // that came with one answer
  x.w.forget();
  x.w.script(std::move(rounds));
  x.w.writes("When do the figs want water?");
  (void)x.w.gets("text", kFigs);
  return x.w.gets("voice", ".mp3", waitMs) ? x.w.count("voice", ".mp3") : 0;
}
// The turn before has ended: in the moment its answer goes out a new message would read that it waits.
void rests(Day& x) {
  for (int k = 0; k < 500 && !has(x.d.page("GET", "/api/state").second, "\"turnInFlight\":false"); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
std::string answerTo(Day& x, const std::string& words, const std::string& chat) {
  rests(x);
  x.w.forget();
  x.w.writes(words, chat);
  (void)x.w.await([&] { return std::any_of(x.w.sent.begin(), x.w.sent.end(), [&](const auto& s) { return s.chat == chat && s.how == "text"; }); });
  return x.w.all(chat);
}
void caseVoice(ndtest::Ctx& c) {
  std::printf("  (d) spoken replies\n");
  Day x(Start::Created);
  const std::string answer = kFigs;
  const auto asks = [&x](std::vector<Round> rounds, int waitMs = 600) { return voiceNotes(x, std::move(rounds), waitMs); };
  c.ok(asks({say(answer)}) == 0, "open, and nobody asked: no voice note, no cost");
  c.ok(has(x.w.request(), "send kind voice when the person asks for one"), "the assistant knows that it can, and when");
  const auto command = [&x](const std::string& words) { return answerTo(x, words, kChat); };
  std::string said = command("/voice");
  c.ok(has(said, "when you ask for one") && has(said, "about 11 credits a minute") && has(said, "/voice on"), "/voice: how it stands: " + said);
  said = command("/voice on");
  c.ok(has(said, "Every reply in Telegram also comes as a voice note") && has(said, "helpers") && has(said, "about 11 credits a minute") && has(said, "/voice off"), "/voice on: " + said);
  c.ok(asks({say(answer)}, 9000) == 1 && x.w.place(answer) < x.w.place(".mp3"), "each answer: its words, then the voice note: " + x.w.all());
  c.ok(asks({call("send", "{\"kind\":\"voice\",\"text\":\"Every second day.\"}"), say(answer)}, 9000) == 1, "the assistant spoke itself: " + x.w.all());
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  c.ok(x.w.count("voice", ".mp3") == 1, "never twice: " + x.w.all());
  c.ok(has(x.w.request(), "is also sent as a voice note of the same words"), "the assistant knows it");
  c.ok(asks({say(answer + std::string(4000, 'x'))}) == 0, "an answer too long to speak stays text");
  x.d.stop();
  x.d.start(kKey);
  c.ok(asks({say(answer)}, 9000) == 1, "still so after a restart");
  x.w.set([](World& w) { w.modelStatus = 402; });
  x.w.forget();
  x.w.writes("And the roses?");
  c.ok(x.w.gets("text", kTopUp) && !x.w.gets("voice", ".mp3", 300), "a line about the credit is not spoken");
  x.w.set([](World& w) { w.modelStatus = 0; });
  nimbusd::vclock::advance(900);
  said = command("/voice OFF");
  c.ok(has(said, "when you ask for one") && asks({say(answer)}) == 0, "/voice off: " + said);
  c.ok(spoken(x), "and asked for one, it still speaks: " + x.w.all());
}
// Lane E2-CURA: /voice on promised a voice note with every reply. Where the account does not pay for one, the chat reads so once.
void caseUnspoken(ndtest::Ctx& c) {
  std::printf("  (d3) /voice on, and no credit for speech\n");
  Day x(Start::Created);
  (void)answerTo(x, "/voice on", kChat);
  c.ok(voiceNotes(x, {say(kFigs)}, 9000) == 1, "a voice note while there is credit: " + x.w.all());
  x.w.set([](World& w) { w.abilityRefusal = kNoCredit; });
  c.ok(voiceNotes(x, {say(kFigs)}) == 0 && x.w.gets("text", "No voice note with this reply: "), "without it, the reply comes and the reason with it: " + x.w.all());
  c.ok(x.w.count("text", "dd credits at app.cumulo-nimbus.ai") == 1, "and the way on: " + x.w.all());
  for (int k = 0; k < 2; ++k) c.ok(voiceNotes(x, {say(kFigs)}) == 0 && !x.w.count("text", "No voice note"), "said once: " + x.w.all());
  x.w.set([](World& w) { w.abilityRefusal.clear(); });
  nimbusd::vclock::advance(4000);   // the pause after a refusal is over, and the list is read again
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  c.ok(voiceNotes(x, {say(kFigs)}, 9000) == 1, "credit was added: spoken again: " + x.w.all());
}
// Who sets it, and where.
void caseVoiceSet(ndtest::Ctx& c) {
  std::printf("  (d2) /voice for a member, the page's switch, an update\n");
  Day x(Start::Created);
  const auto command = [&x](const std::string& words, const std::string& chat = kChat) { return answerTo(x, words, chat); };
  x.greeted(kChat);
  x.d.pairs("777", /*owner=*/false);
  c.ok(x.w.await([&x] { return !x.w.sent.empty() && x.w.sent.back().chat == "777"; }), "a member is greeted as well");
  std::string said = command("/voice on", "777");
  c.ok(has(said, "Only the owner") && has(said, "own chat") && voiceNotes(x, {say(kFigs)}) == 0, "a member changes nothing, and reads where it is changed: " + said);
  c.ok(has(command("/help"), "/voice on") && !has(command("/help", "777"), "/voice"), "/help names it to the owner alone: " + command("/help", "777"));
  (void)x.d.page("POST", "/api/orch", "ttsOn=0");
  c.ok(has(x.d.page("GET", "/api/orch").second, "\"ttsOn\":false"), "switched off on the page");
  said = command("/voice");
  c.ok(has(said, "Spoken replies are off") && has(said, "Abilities"), "/voice says so: " + said);
  x.d.stop();
  x.d.start(kKey);
  x.w.script({call("send", "{\"kind\":\"voice\",\"text\":\"Every second day.\"}"), say("There.")});
  x.w.writes("Say it aloud.");
  c.ok(x.w.gets("text", "There.") && !x.w.count("voice", ".mp3"), "and stays off after a restart");
  said = command("/voice on");
  c.ok(has(said, "Every reply") && has(x.d.page("GET", "/api/orch").second, "\"ttsOn\":true"), "on again from Telegram, and the page shows it");
  (void)x.d.page("POST", "/api/chat", "text=%2Fvoice%20off");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  c.ok(voiceNotes(x, {say(kFigs)}) == 0, "the page's chat takes the command too");

  Day old(Start::Old65, "day1o");   // v6.5 with spoken replies that were on once: their price was told, and "on" is not there
  old.d.stop();
  uint32_t abil = uint32_t(std::stoul(told65()));
  abil = o::withTold(abil, o::Ability::VoiceOut, o::Who::Cumulo, true);
  old.d.write("mem/settings.json", std::string(kSettings52) + ",\"abil\":" + std::to_string(abil) + "}");
  old.d.start(kKey);
  c.ok(!spoken(old) && !old.w.count("voice", ".mp3"), "switched off in v6.5: it stays off after the update");
}

// (e) The first words.
void caseHello(ndtest::Ctx& c) {
  std::printf("  (e) the first words\n");
  Day x(Start::Created);
  c.ok(x.w.gets("text", "Your assistant is ready.") && x.w.count("text", "Your assistant is ready.") == 1, "a chat that is let in is greeted, once: " + x.w.all());
  (void)x.d.page("POST", "/api/orch", "imageOn=0");
  (void)x.d.page("POST", "/api/orch", "codeOn=0");
  (void)x.d.page("POST", "/api/orch", "ttsOn=0");
  x.w.forget();
  x.w.writes("/start");
  (void)x.w.gets("text", "ready");
  const std::string said = x.w.all();
  c.ok(has(said, "search the web") && !has(said, "make pictures") && !has(said, "Make me a picture") && !has(said, "charts") && !has(said, "answer with"),
       "only what is open: " + said);
  c.eqi(int(x.w.to("/responses")), 0, "no paid request for it");
  {
    Day m(Start::Member);
    m.greeted(kChat);
    c.ok(m.w.count("text", "Your assistant is ready.", kMember) == 1 && !has(m.w.all(kMember), "emind") && has(m.w.all(kMember), "Try one of these"),
         "a second person is not offered reminders, which only the owner can set: " + m.w.all(kMember));
    c.ok(has(m.w.all(kChat), "remind you") && has(m.w.all(kChat), "Remind me in 10 minutes"), "the owner is");
  }
  {
    Day e(Start::Created);   // the wallet was found empty a moment ago
    e.w.set([](World& s) { s.modelStatus = 402; });
    e.w.writes("Hello?");
    (void)e.w.gets("text", kTopUp);
    for (const char* words : {"/start", "/voice"}) {
      rests(e);
      e.w.forget();
      e.w.writes(words);
      c.ok(e.w.await([&e] { return !e.w.sent.empty(); }) && has(e.w.all(), "Add credits at app.cumulo-nimbus.ai"), std::string(words) + " with no credit: " + e.w.all());
    }
    e.d.pairs(kMember, /*owner=*/false);
    e.greeted(kMember);
    c.ok(!has(e.w.all(kMember), "redit") && has(e.w.all(kMember), "can't answer right now"), "a member hears that it can't answer, not why: " + e.w.all(kMember));
  }
  {
    World w;
    w.abilitiesStatus = 500;
    Daemon d(w, "day1i");
    d.start(kKey);
    d.pairs();
    c.ok(w.gets("text", "Cumulo couldn't be asked"), "the list could not be read: the greeting says so: " + w.all());
    w.set([](World& s) { s.abilitiesStatus = 200; });
    w.forget();
    w.writes("/start");
    c.ok(w.gets("text", "make pictures") && !has(w.all(), "couldn't be asked"), "/start asks again: " + w.all());
  }
  World w;
  Daemon d(w, "day1h");
  d.start(nullptr);
  d.pairs();
  c.ok(w.gets("text", "Add a Cumulo key"), "no key yet: what is missing, and where: " + w.all());
  w.forget();
  w.writes("Hello?");
  c.ok(w.gets("text", "Add a Cumulo key") && !w.count("text", "stopped working") && w.to("/responses") + w.to("/completions") == 0,
       "a message before the key: the same, and no request goes out: " + w.all());
}

// (e2) Round 3 of E2-REL660: what he wrote in the web chat stays there, with its answer. The page draws the chat from the stored
// rows a second after each answer, so one that is not stored is gone.
void casePageChat(ndtest::Ctx& c) {
  std::printf("  (e2) the web chat keeps what was said\n");
  World w;
  Daemon d(w, "day1w");
  d.start(nullptr);
  const auto says = [&](const std::string& words) {
    const std::string turn = field(d.page("POST", "/api/chat", "text=" + words).second, "turn");
    std::string got;
    for (int k = 0; k < 300 && field(got, "done") != "true"; ++k) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      got = d.page("GET", "/api/chat?turn=" + turn).second;
    }
    return field(got, "reply");
  };
  const auto rows = [&] {   // oldest first, "<role>: <text>"
    JsonDocument j;
    (void)deserializeJson(j, d.page("GET", "/api/mem/episodic?limit=50").second);
    std::string out;
    for (JsonObjectConst m : j["messages"].as<JsonArrayConst>()) out = std::string(m["role"] | "") + ": " + (m["text"] | "") + "\n" + out;
    return out;
  };
  const std::string none = says("Hello%2C+who+are+you%3F");
  c.ok(has(none, "no AI service yet"), "without a key: " + none);
  c.ok(has(rows(), "user: Hello, who are you?\nassistant: " + none), "his message stands above its answer: " + rows());
  (void)d.setsKey();
  w.script({say("I am Nimbus.")});
  c.eq(says("And+now%3F"), "I am Nimbus.", "with a key he is answered");
  c.ok(has(w.request(), "Hello, who are you?"), "...and the assistant knows what he wrote before");
  for (const char* typed : {"%2Fok+9", "%2Floops", "%2Fprefs", "%2Fbudget"}) {
    const std::string answer = says(typed);
    c.ok(!answer.empty() && has(rows(), ": " + answer), std::string("the answer to ") + typed + " stays: " + answer);
  }
}

// (f) Cumulo's list: read with the key, asked again when it did not come, and one sentence meanwhile.
void caseList(ndtest::Ctx& c) {
  std::printf("  (f) the list of the abilities\n");
  {
    Day x(Start::Later);
    c.ok(x.w.await([&x] {
      for (const std::string& p : x.w.paths)
        if (ends(p, "/router/abilities")) return true;
      return false;
    }), "read when the key is saved, before anybody writes");
  }
  World w;
  w.abilitiesStatus = 500;
  Daemon d(w, "day1l");
  d.start(kKey);
  d.pairs();
  w.script({say("Not now.")});
  w.writes("Make me a picture.");
  c.ok(w.gets("text", "Not now.") && has(w.request(), "Cumulo has not said yet what this key may do"), "not readable: the assistant knows why: " + w.all());
  w.file("F1", "OggS" + std::string(3000, 'v'));
  w.comes("\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":3}");
  c.ok(w.gets("text", "couldn't be asked what your key can do"), "a voice note: one sentence says what is wrong: " + w.all());
  w.set([](World& s) { s.abilitiesStatus = 200; });
  w.script({more("image_generate", "{\"prompt\":\"A red cat\"}"), sendOf("photo", "images"), say("Here is your cat.")});
  w.writes("Make me a picture of a red cat.");
  c.ok(w.gets("text", "Here is your cat.") && w.gets("photo", kPicture, 50), "the next message finds it: " + w.all());
  {
    World slow;
    slow.abilitiesStatus = 500;
    Daemon s(slow, "day1s");
    s.start(kKey);
    s.pairs();
    (void)slow.await([&slow] { return !slow.sent.empty(); });
    slow.forget();
    slow.listHangsMs = 2500;
    slow.script({say("ANSWER.")});
    slow.writes("Hello?");
    const auto typing = [&slow] {
      size_t n = 0;
      for (const std::string& p : slow.paths) n += has(p, "/sendChatAction");
      return n > 0;
    };
    c.ok(slow.await(typing, 1500) && !has(slow.all(), "ANSWER."), "Cumulo takes its time: the person sees typing meanwhile");
    c.ok(slow.gets("text", "ANSWER.", 15000), "and is answered");
    slow.listHangsMs = 0;
  }
}

// (g) Messages that come in other ways.
const char kGroup[] = "-100500";
std::string photoIn(const std::string& id, const std::string& more) {
  return "\"media_group_id\":\"g1\",\"photo\":[{\"file_id\":\"" + id + "\",\"width\":9,\"height\":9}]" + more;
}
void caseWays(ndtest::Ctx& c) {
  std::printf("  (g) two at once, before the start, an album, a file without words, a group\n");
  {
    Day x(Start::Created);
    x.w.script({say("ONE."), say("TWO.")});
    x.w.comeTogether({"\"text\":\"first?\"", "\"text\":\"second?\""});
    c.ok(x.w.gets("text", "TWO.") && x.w.count("text", "ONE.") == 1 && x.w.place("ONE.") < x.w.place("TWO.") && has(x.w.request(1), "first?"),
         "two messages at once: each is answered: " + x.w.all());
  }
  {
    World w;
    Daemon d(w, "day1w");
    olderFiles(d, "");
    w.script({say("Every second day.")});
    w.file("F1", "OggS" + std::string(3000, 'v'));
    w.comes("\"voice\":{\"file_id\":\"F1\",\"mime_type\":\"audio/ogg\",\"duration\":3}");
    d.start(kKey);
    c.ok(w.gets("text", "Every second day.") && has(w.request(), "When do the figs want water?"), "a voice note from before the start: " + w.all());
  }
  {
    Day x(Start::Created);
    x.w.script({say("Three trees.")});
    for (const char* id : {"A1", "A2", "A3"}) x.w.file(id, std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, id[1]));
    x.w.comeTogether({photoIn("A1", ",\"caption\":\"Which trees are these?\""), photoIn("A2", ""), photoIn("A3", "")});
    const bool came = x.w.gets("text", "Three trees.");
    size_t pictures = 0;
    const std::string q = x.w.request();
    for (size_t at = q.find("data:image"); at != std::string::npos; at = q.find("data:image", at + 1)) ++pictures;
    c.ok(came && pictures == 3 && has(q, "Which trees are these?"), "an album is one message with three photos: " + std::to_string(pictures) + "\n" + x.w.all());
  }
  {
    Day x(Start::Created);
    x.w.script({say("A table of prices.")});
    x.w.file("D1", "what,sum\nshed,700\n");
    x.w.comes("\"document\":{\"file_id\":\"D1\",\"file_name\":\"\xD7\x94\xD7\xA6\xD7\xA2\xD7\x94.csv\",\"file_size\":18}");
    c.ok(x.w.gets("text", "A table of prices.") && has(x.w.request(), "inbox/") && has(x.d.page("GET", "/api/files/list?project=inbox").second, ".csv"),
         "a file with a Hebrew name and no words: " + x.w.all());
  }
  {
    Day x(Start::Created);
    x.d.pairs(kGroup, /*owner=*/false);
    x.greeted(kGroup);
    c.ok(has(x.w.all(kGroup), "ready") && !has(x.w.all(kGroup), "emind"), "a group is greeted without what only the owner can have: " + x.w.all(kGroup));
    x.w.writer = kGroup;
    c.ok(readsWord(x), "in a group: a Word file is read: " + x.w.all());
    c.ok(web(x), "in a group: a question for the web: " + x.w.all());
    x.w.forget();
    x.w.writes("/voice@day_one_bot on");
    c.ok(x.w.gets("text", "own chat"), "the owner in a group reads where /voice is set: " + x.w.all());
  }
}
// (h) What was set, or is changed.
void caseSet(ndtest::Ctx& c) {
  std::printf("  (h) another key, the time zone, abilities switched off before an update\n");
  {
    Day x(Start::Created);
    x.w.script({say("ONE.")});
    x.w.writes("Hi");
    (void)x.w.gets("text", "ONE.");
    std::string free = wholeList();
    free.replace(free.find("\"charged\":true"), 14, "\"charged\":false");
    x.w.set([&free](World& w) { w.abilities = free; });
    (void)x.d.page("POST", "/api/orch", "cumuloKey=cumulo_sk_test_other");
    x.w.forget();
    c.ok(picture(x) && !x.w.count("text", "costs about"), "another key, and nothing is charged for it: a picture at once: " + x.w.all());
  }
  {
    Day x(Start::Created);
    x.w.script({say("ONE."), say("TWO.")});
    x.w.writes("Hi");
    c.ok(x.w.gets("text", "ONE.") && x.turnHas("Time zone: UTC, not set (page: Device > Mode & identity)."), "the assistant knows that nobody chose the time zone");
    (void)x.d.page("POST", "/api/config", "devTz=Europe%2FLondon");
    x.w.writes("Hi");
    c.ok(x.w.gets("text", "TWO.") && x.turnHas("Time zone: Europe/London."), "and then the chosen one");
  }
  struct Stored {
    const char* name;
    std::string more;
    bool (*shut)(Day&);
    bool (*open)(Day&);
  };
  const uint32_t told = uint32_t(std::stoul(told65()));
  const auto without = [told](o::Ability a) { return ",\"abil\":" + std::to_string(o::withOn(told, a, false)); };
  const Stored kStored[] = {{"web search off", without(o::Ability::Search), web, picture},
                            {"pictures off", without(o::Ability::ImageMake), picture, web},
                            {"voice notes off", without(o::Ability::VoiceIn), voiceNote, web},
                            {"code off", ",\"codeOn\":false,\"abil\":" + std::to_string(told), chart, web}};
  for (const Stored& s : kStored) {
    Day x(Start::Old65);
    x.d.stop();
    x.d.write("mem/settings.json", std::string(kSettings52) + s.more + "}");
    x.d.start(kKey);
    c.ok(!s.shut(x), std::string(s.name) + " before the update stays so: " + x.w.all());
    x.w.forget();
    c.ok(s.open(x), std::string(s.name) + ", and the rest works: " + x.w.all());
  }
}

// Each part in a process of its own, all at once: a part starts daemon after daemon and waits most of its time. What a part
// printed is shown when it is done, one after the other.
struct Part {
  std::function<void(ndtest::Ctx&)> run;
  FILE* out = nullptr;
  pid_t pid = 0;
};
void startPart(Part& p) {
  p.out = std::tmpfile();
  std::fflush(nullptr);
  p.pid = fork();
  if (p.pid != 0) return;
  (void)dup2(fileno(p.out), STDOUT_FILENO);
  ndtest::Ctx c;
  p.run(c);
  std::printf("part: %d checks, %d failures\n", c.checks, c.failures);
  std::fflush(nullptr);
  _exit(0);
}
void endPart(ndtest::Ctx& c, Part& p) {
  int status = 0, checks = 0, failures = 0;
  (void)waitpid(p.pid, &status, 0);
  std::rewind(p.out);
  bool whole = false;
  for (char line[8192]; std::fgets(line, sizeof line, p.out);)
    if (std::sscanf(line, "part: %d checks, %d failures", &checks, &failures) == 2) whole = true;
    else std::fputs(line, stdout);
  std::fclose(p.out);
  c.checks += checks, c.failures += failures;
  if (!whole) c.ok(false, "a part ended early, status " + std::to_string(status));
}

}  // namespace

int main(int argc, char** argv) {
  ndtest::Ctx c;
  nimbus::orch::setPlace(nimbus::orch::Place::Instance);   // as main() does first thing
  c.suite = "the first message after the Cumulo key";
  std::printf("=== %s ===\n", c.suite);
  const char* only = argc > 1 ? argv[1] : nullptr;
  std::vector<Part> parts;
  for (const StartRow& s : kStarts) parts.push_back({[&s, only](ndtest::Ctx& k) { caseLines(k, s, only); }});
  const std::pair<const char*, void (*)(ndtest::Ctx&)> rest[] = {
      {"credit", caseCredit}, {"credit", caseSmallCredit}, {"routine", caseRoutineCredit}, {"routine", caseRoutineServices}, {"unspoken", caseUnspoken}, {"credit", caseListClosed},
      {"prices", casePrices}, {"prices", casePricesOwed}, {"prices", casePricesOnPage}, {"night", casePricesAtNight}, {"night", caseGuestAtNight},
      {"night", caseRefusedByDay}, {"night", caseRefusedAtNight},
      {"voice", caseVoice},   {"voice", caseVoiceSet},     {"hello", caseHello},       {"pagechat", casePageChat}, {"list", caseList},     {"ways", caseWays},
      {"ways", caseSet}};
  for (const auto& r : rest)
    if (!only || has(only, r.first)) parts.push_back({r.second});
  for (Part& p : parts) startPart(p);
  for (Part& p : parts) endPart(c, p);

  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
