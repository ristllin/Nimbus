// test_hosted_day_one - lane E2-DAY1: whatever a person asks for on Telegram works in the first message after the Cumulo
// key is there, with no setting touched. The whole daemon runs (day_one_rig.h); Telegram, Cumulo and the model are a server
// on this machine. Each line below is one wish, tried on a fresh instance of each start:
//   created  the key came with the instance;  page  it was saved on the page just before;  v5.2.1, v6.5  the instance was
//   updated with that release's files and its key;  later  the instance had run without a key and had answered so.
// Checked is what reaches Telegram. Then: the prices, the spoken replies and /voice, /start, no credit, a list that cannot
// be read.
#define main nimbusd_main
#include "../src/main.cpp"
#undef main

#include <map>

#include "day_one_rig.h"
#include "office_files.h"

namespace {

using namespace dayone;
namespace o = nimbus::orch;

enum class Start { Created, Page, Old52, Old65, Later };
struct StartRow {
  Start start;
  const char* name;
};
const StartRow kStarts[] = {{Start::Created, "created"}, {Start::Page, "page"}, {Start::Old52, "v5.2.1"}, {Start::Old65, "v6.5"}, {Start::Later, "later"}};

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
    if (s == Start::Created) d.start(kKey), d.pairs();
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
bool reminds(Day& x) {
  const time_t at = nimbusd::vclock::now() + 1200;
  struct tm g{};
  gmtime_r(&at, &g);
  char when[20];
  std::snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min);
  x.w.script({call("schedule", std::string("{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"") + when + "\",\"text\":\"Water the figs\"}"), say("I will.")});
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

struct Line {
  const char* name;
  bool (*works)(Day&);
};
const Line kLines[] = {
    {"a question for the web", web},     {"a picture is made", picture},       {"a photo with a question", photo},
    {"a voice note", voiceNote},         {"an answer by voice", spoken},       {"a PDF is made", makesPdf},
    {"a chart", chart},                  {"an Excel file", excel},             {"reads .pdf", readsPdf},
    {"reads .docx", readsWord},          {"reads .xlsx", readsExcel},          {"reads .pptx", readsSlides},
    {"reads .csv", readsCsv},            {"reads .txt", readsText},            {"saves, sends again", saves},
    {"reminds", reminds},                {"remembers", remembers},             {"a helper with a file", helper},
    {"/help", help},                     {"/start", starts},
};

void caseLines(ndtest::Ctx& c, const char* only) {
  std::printf("  (a) every wish as the first message after the key\n");
  std::map<std::string, std::string> table;
  for (const Line& l : kLines) {
    if (only && !has(l.name, only)) continue;
    for (const StartRow& s : kStarts) {
      Day x(s.start);
      const bool works = l.works(x);
      std::string went = x.w.all();
      c.ok(works, std::string(l.name) + ", " + s.name + (works ? "" : ": " + went));
      table[l.name] += works ? " yes |" : " no |";
    }
  }
  std::printf("\n  | wish |");
  for (const StartRow& s : kStarts) std::printf(" %s |", s.name);
  std::printf("\n");
  for (const Line& l : kLines)
    if (table.count(l.name)) std::printf("  | %s |%s\n", l.name, table[l.name].c_str());
}

// (b) No credit, and credit that ends in the middle of a turn: one true sentence that says how it goes on.
void caseCredit(ndtest::Ctx& c) {
  std::printf("  (b) the credit\n");
  for (const StartRow& s : kStarts) {
    Day x(s.start);
    x.w.modelStatus = 402;
    x.w.abilities = closedList();
    x.w.forget();
    x.w.writes("When did the bridge open?");
    const bool said = x.w.gets("text", "redit");
    c.ok(said && x.w.gets("text", "app.cumulo-nimbus.ai", 50), std::string("none left, ") + s.name + ": " + x.w.all());
  }
  Day x(Start::Created);
  x.w.creditEnds = true;
  x.w.script({call("web_search", R"({"query":"bridge"})"), say("never")});
  x.w.writes("When did the bridge open?");
  c.ok(x.w.gets("text", "redit") && x.w.gets("text", "app.cumulo-nimbus.ai", 50), "it ends in the middle: " + x.w.all());
}

}  // namespace

int main(int argc, char** argv) {
  ndtest::Ctx c;
  nimbus::orch::setPlace(nimbus::orch::Place::Instance);   // as main() does first thing
  c.suite = "the first message after the Cumulo key";
  std::printf("=== %s ===\n", c.suite);
  const char* only = argc > 1 ? argv[1] : nullptr;
  caseLines(c, only);
  if (!only) caseCredit(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
